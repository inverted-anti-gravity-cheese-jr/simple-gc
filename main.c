#include <stdio.h>
#include <string.h>
#include <signal.h>
#include <dlfcn.h>
#include "types.h"
#include "gc.h" /* only for MAX_ROOTS; no implementation is linked in */
#include "raylib.h"

/* Payload size of each test object (80 B each together with the header,
   so the 4096 B heap holds 51 of them and then almost ends). */
#define CHUNK 56

#define WIN_W 1100
#define WIN_H 720

/* Usage:
     ./myapp [--once] [path-to-libsimplegc.so]

   default   open a raylib window and run the fill/drop/GC simulation
             forever, until the window is closed (X button or ESC) or
             SIGINT/SIGTERM arrives.
   --once    run the five-phase console test once and exit (no window).

   The test does not link against the GC/heap implementation. Instead it
   loads libsimplegc.so at runtime and resolves the public API (declared
   in heap.h / gc.h) with dlsym. The types and constants still come from
   the headers, which contain no code. The pointers are prefixed with
   "fn" so they don't collide with the declarations from gc.h. */

static void *lib;
static const char *g_lib_path;

static void (*fnHeapInit)(size_t size);
static void (*fnHeapShutdown)(void);
static Object *(*fnAlloc)(size_t size);
static size_t (*fnHeapUsed)(void);
static size_t (*fnHeapFreeSpace)(void);
static size_t (*fnHeapCapacity)(void);
static unsigned char *(*fnHeapBase)(void);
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
        fprintf(stderr, "hint: run `make` first to build libsimplegc.so\n");
        return -1;
    }
    LOAD(HeapInit, fnHeapInit);
    LOAD(HeapShutdown, fnHeapShutdown);
    LOAD(Alloc, fnAlloc);
    LOAD(HeapUsed, fnHeapUsed);
    LOAD(HeapFreeSpace, fnHeapFreeSpace);
    LOAD(HeapCapacity, fnHeapCapacity);
    LOAD(HeapBase, fnHeapBase);
    LOAD(HeapDebugPrint, fnHeapDebugPrint);
    LOAD(RegisterRoot, fnRegisterRoot);
    LOAD(UnregisterRoot, fnUnregisterRoot);
    LOAD(GarbageCollect, fnGarbageCollect);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Console test (--once): the original five-phase check, no window.   */
/* ------------------------------------------------------------------ */

static int RunConsoleTest(void) {
    printf("Loaded GC/heap implementation from %s\n", g_lib_path);

    fnHeapInit(HEAP_DEFAULT_SIZE);

    static Object *keep[MAX_ROOTS];
    size_t kept = 0;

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

    size_t used_before = fnHeapUsed();
    Object *probe = keep[1];
    printf("Phase 3: running GarbageCollect()...\n");
    fnGarbageCollect();
    printf("         reclaimed %zu B; live object moved by compaction: %p -> %p\n",
           used_before - fnHeapUsed(), (void *)probe, (void *)keep[1]);
    fnHeapDebugPrint("after GC + compaction");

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

    Object *big = fnAlloc(fnHeapFreeSpace() + 1);
    printf("Phase 5: allocating more than the free space with all objects live -> %s\n",
           big ? "unexpectedly succeeded" : "correctly failed (out of memory)");
    fnHeapDebugPrint("final state");

    fnHeapShutdown();
    return 0;
}

/* ------------------------------------------------------------------ */
/* Visual mode: permanent fill/drop/GC simulation with raylib.        */
/* ------------------------------------------------------------------ */

#define HISTORY_LEN 4096 /* one sample per frame; ~68 s at 60 fps */

typedef enum { PH_FILL, PH_DROP, PH_GC, PH_LINGER } Phase;

static Phase phase;
static float phase_timer;      /* seconds until the next simulation action */
static Object *keep[MAX_ROOTS]; /* root slots; NULL = not registered */
static size_t kept;
static size_t drop_index;      /* next root slot to drop in PH_DROP */
static size_t gc_count;
static size_t last_reclaimed;
static size_t total_allocated;

static size_t history[HISTORY_LEN];
static bool history_gc[HISTORY_LEN]; /* true on the sample taken right after a GC */
static size_t history_head;          /* next write slot */
static size_t history_count;
static bool pending_gc_mark;

static volatile sig_atomic_t stop_requested;
static void OnSignal(int sig) { (void)sig; stop_requested = 1; }

#define COLOR_BG      (Color){ 24, 24, 32, 255 }
#define COLOR_PANEL   (Color){ 40, 40, 52, 255 }
#define COLOR_FREE    (Color){ 55, 55, 68, 255 }
#define COLOR_ROOTED  (Color){ 60, 200, 90, 255 }
#define COLOR_MARKED  (Color){ 230, 190, 60, 255 }
#define COLOR_GARBAGE (Color){ 220, 70, 70, 255 }
#define COLOR_TEXT    (Color){ 230, 230, 235, 255 }
#define COLOR_DIM     (Color){ 150, 150, 160, 255 }
#define COLOR_GRAPH   (Color){ 90, 200, 250, 255 }

static const char *PhaseName(void) {
    switch (phase) {
    case PH_FILL:   return "FILL   (allocating; every 3rd object is rooted)";
    case PH_DROP:   return "DROP   (unregistering roots -> objects become garbage)";
    case PH_GC:     return "GC     (mark & sweep + compaction)";
    case PH_LINGER: return "LINGER (compacted heap; free space is one block)";
    }
    return "?";
}

static bool IsRooted(const Object *obj) {
    for (size_t i = 0; i < kept; i++) {
        if (keep[i] == obj) return true;
    }
    return false;
}

static size_t CountObjects(void) {
    unsigned char *base = fnHeapBase();
    size_t used = fnHeapUsed();
    size_t count = 0;
    for (Object *o = (Object *)base; (unsigned char *)o < base + used; )
        o = (Object *)((unsigned char *)o + sizeof(Object) + o->size), count++;
    return count;
}

/* One simulation action; the caller paces these via phase_timer. */
static void SimTick(void) {
    switch (phase) {
    case PH_FILL: {
        bool room = fnHeapFreeSpace() > sizeof(Object) + CHUNK;
        if (room && kept < MAX_ROOTS - 4) {
            Object *o = fnAlloc(CHUNK);
            if (o) {
                total_allocated++;
                if (total_allocated % 3 == 0) {
                    keep[kept] = o;
                    fnRegisterRoot(&keep[kept]);
                    kept++;
                }
                phase_timer = 0.10f;
                break;
            }
        }
        phase = PH_DROP; /* heap (almost) full: start dropping roots */
        drop_index = 0;
        phase_timer = 0.6f;
        break;
    }
    case PH_DROP:
        if (drop_index < kept) {
            fnUnregisterRoot(&keep[drop_index]);
            keep[drop_index] = NULL;
            drop_index += 2; /* drop every other root */
            phase_timer = 0.20f;
        } else {
            phase = PH_GC;
            phase_timer = 0.4f;
        }
        break;
    case PH_GC: {
        size_t before = fnHeapUsed();
        fnGarbageCollect();
        last_reclaimed = before - fnHeapUsed();
        gc_count++;
        pending_gc_mark = true;
        phase = PH_LINGER;
        phase_timer = 2.0f; /* let the compacted heap stay visible */
        break;
    }
    case PH_LINGER:
        phase = PH_FILL;
        phase_timer = 0.2f;
        break;
    }
}

static void DrawHeapBar(int x, int y, int w, int h) {
    size_t cap = fnHeapCapacity();
    unsigned char *base = fnHeapBase();
    size_t used = fnHeapUsed();

    DrawRectangle(x, y, w, h, COLOR_FREE); /* free space backdrop */
    if (cap == 0 || !base) return;

    float scale = (float)w / (float)cap;
    for (Object *o = (Object *)base; (unsigned char *)o < base + used; ) {
        size_t off = (size_t)((unsigned char *)o - base);
        size_t sz = sizeof(Object) + o->size;
        int ow = (int)(sz * scale);
        Color c = IsRooted(o) ? COLOR_ROOTED : (o->marked ? COLOR_MARKED : COLOR_GARBAGE);
        DrawRectangle(x + (int)(off * scale), y, ow > 1 ? ow - 1 : 1, h, c);
        o = (Object *)((unsigned char *)o + sz);
    }
    DrawRectangleLines(x, y, w, h, COLOR_DIM);
}

static void DrawHistory(int x, int y, int w, int h) {
    double cap = (double)fnHeapCapacity();
    DrawRectangle(x, y, w, h, COLOR_PANEL);
    if (cap <= 0 || history_count == 0) return;

    int n = (int)history_count;
    int stride = n / w + 1;
    int prev_x = -1, prev_y = -1;
    for (int i = 0; i < n; i += stride) {
        size_t idx = (history_head + HISTORY_LEN - history_count + i) % HISTORY_LEN;
        int age = n - 1 - i; /* 0 = newest sample, drawn at the right edge */
        int px = x + w - 1 - (int)((double)age / (HISTORY_LEN - 1) * (w - 1));
        int py = y + h - 1 - (int)((double)history[idx] / cap * (h - 2));
        if (prev_x >= 0) {
            DrawLineEx((Vector2){(float)prev_x, (float)prev_y},
                       (Vector2){(float)px, (float)py}, 2.0f, COLOR_GRAPH);
        }
        prev_x = px;
        prev_y = py;
    }
    for (size_t i = 0; i < history_count; i++) { /* GC event markers */
        size_t idx = (history_head + HISTORY_LEN - history_count + i) % HISTORY_LEN;
        if (!history_gc[idx]) continue;
        int age = (int)(history_count - 1 - i);
        int px = x + w - 1 - (int)((double)age / (HISTORY_LEN - 1) * (w - 1));
        DrawLine(px, y, px, y + h - 1, Fade(COLOR_MARKED, 0.45f));
    }
    DrawRectangleLines(x, y, w, h, COLOR_DIM);
}

static void DrawLegendItem(int x, int y, Color c, const char *label) {
    DrawRectangle(x, y, 16, 16, c);
    DrawText(label, x + 24, y, 16, COLOR_TEXT);
}

static int RunVisual(void) {
    signal(SIGINT, OnSignal);
    signal(SIGTERM, OnSignal);

    fnHeapInit(HEAP_DEFAULT_SIZE);
    phase = PH_FILL;
    phase_timer = 0.5f;

    InitWindow(WIN_W, WIN_H, "simple-gc - live heap visualization");
    SetTargetFPS(60);

    while (!WindowShouldClose() && !stop_requested) {
        float dt = GetFrameTime();
        if (dt > 0.1f) dt = 0.1f; /* clamp after window drags etc. */
        phase_timer -= dt;
        if (phase_timer <= 0) SimTick();

        /* one history sample per frame */
        history[history_head] = fnHeapUsed();
        history_gc[history_head] = pending_gc_mark;
        pending_gc_mark = false;
        history_head = (history_head + 1) % HISTORY_LEN;
        if (history_count < HISTORY_LEN) history_count++;

        BeginDrawing();
        ClearBackground(COLOR_BG);

        DrawText("simple-gc - live heap visualization", 40, 18, 28, COLOR_TEXT);
        DrawText(TextFormat("GC/heap implementation loaded at runtime from %s", g_lib_path),
                 40, 54, 16, COLOR_DIM);
        DrawText(TextFormat("phase: %s", PhaseName()), 40, 84, 20, COLOR_TEXT);
        DrawText(TextFormat("objects: %zu   used: %zu / %zu B   free: %zu B",
                            CountObjects(), fnHeapUsed(), fnHeapCapacity(), fnHeapFreeSpace()),
                 40, 112, 20, COLOR_TEXT);
        DrawText(TextFormat("roots: %zu   GC runs: %zu   last GC reclaimed: %zu B   allocated total: %zu",
                            kept, gc_count, last_reclaimed, total_allocated),
                 40, 140, 20, COLOR_TEXT);

        DrawText("heap buffer (one block per object, width proportional to size)",
                 40, 166, 16, COLOR_DIM);
        DrawHeapBar(40, 188, WIN_W - 80, 90);

        DrawLegendItem(40, 296, COLOR_ROOTED, "rooted (reachable)");
        DrawLegendItem(300, 296, COLOR_MARKED, "unrooted, marked by last GC");
        DrawLegendItem(590, 296, COLOR_GARBAGE, "unrooted, unmarked");
        DrawLegendItem(850, 296, COLOR_FREE, "free space");

        DrawText(TextFormat("heap usage over time, 0 - %zu B (yellow lines = GC events)",
                            fnHeapCapacity()),
                 40, 330, 16, COLOR_DIM);
        DrawHistory(40, 352, WIN_W - 80, 258);

        DrawText("quit: close the window (X), press ESC, or send SIGINT/SIGTERM",
                 40, 632, 16, COLOR_TEXT);
        DrawText("the simulation runs forever: fill -> drop roots -> GC -> repeat",
                 40, 656, 16, COLOR_DIM);

        EndDrawing();
    }

    for (size_t i = 0; i < kept; i++) {
        if (keep[i]) fnUnregisterRoot(&keep[i]);
    }
    fnHeapShutdown();
    CloseWindow();
    return 0;
}

int main(int argc, char **argv) {
    bool once = false;
    const char *lib_path = "./libsimplegc.so";
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--once") == 0) once = true;
        else lib_path = argv[i];
    }
    g_lib_path = lib_path;

    if (LoadLibrary(lib_path) != 0) return 1;
    int rc = once ? RunConsoleTest() : RunVisual();
    dlclose(lib);
    return rc;
}

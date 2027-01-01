/*
 * Bullet-hell demo for libsimplegc -- every game object lives on the
 * garbage-collected heap.
 *
 * The heap is 200 MB (HeapInit below).  The ONLY root registered with
 * the collector is `g_game`; everything else is reachable from it:
 *
 *   g_game -> Game -> entities (Array) -> Entity objects (walls, enemies,
 *          |                                         bullets, blood, booms)
 *          |-> player (Entity)
 *          |-> assets (raylib Texture2D handle of the sprite sheet)
 *          |-> history ring buffers for the TAB visualization
 *
 * Heap discipline (the GC compacts, i.e. it MOVES objects, so):
 *   - never store a pointer to an object's payload (interior pointer);
 *     always store the Object* itself and reach the payload through
 *     ObjectData() at the moment of use;
 *   - never keep an Object* in a C local or global across a
 *     GarbageCollect(); all game pointers are re-fetched from the root
 *     at the top of every frame;
 *   - GarbageCollect() is called only at the top of the frame, before
 *     any payload pointer is taken.  Alloc() can also run a GC when the
 *     heap is full, but that cannot fire mid-frame here: the heap always
 *     has ~200 MB free at frame start while one frame allocates only a
 *     few KB, so the automatic collection never triggers inside update;
 *   - dead entities are unreferenced by zeroing their array slots, so
 *     the next GC reclaims them (they show as red blocks in the TAB
 *     visualization until then).
 *
 * Controls: WSAD move, mouse aim, hold left mouse button to shoot,
 * TAB toggles the (half-transparent) heap visualization, G forces a GC,
 * ESC quits.  The player has infinite life; enemies die after a few
 * hits.  Enemy bullets can hurt enemies (friendly fire).
 *
 * Usage: ./game [--gc-limit KB] [--frames N] [--screenshot PATH] [--sheet PATH]
 *   --gc-limit KB   run a GC whenever the heap grows past KB (default 128)
 *   --frames N      quit after N frames (handy for automated screenshots)
 *   --screenshot P  save a screenshot on the last frame (with --frames)
 *   --sheet PATH    sprite sheet override (default: probes a few paths)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "types.h"
#include "heap.h"
#include "gc.h"
#include "raylib.h"

/* ------------------------------------------------------------------ */
/* Configuration                                                       */
/* ------------------------------------------------------------------ */

#define HEAP_BYTES   (20u * 1024u * 1024u)  /* 100 MB managed heap */
#define WIN_W        1152
#define WIN_H        720
#define TILE         32
#define MAP_W        56                      /* world size in tiles */
#define MAP_H        40
#define MAX_ENEMIES  12
#define HIST         2048                    /* viz history samples */

#define BULLET_LIFE  2.2f
#define BLOOD_LIFE   8.0f
#define BOOM_LIFE    0.30f
#define PLAYER_SPEED 230.0f
#define PLAYER_R     10.0f
#define ENEMY_R      12.0f
#define BULLET_R     5.0f
#define SHOOT_CD     0.13f
#define PLAYER_BULLET_SPEED 620.0f
#define ENEMY_SIGHT  520.0f

/* Sprite sheet tiles, as col + row * 64 (the sheet is 64 tiles wide).
 * Picked from sprites/spriesheet.png (Dungeon Crawl 32x32 tiles). */
#define TILE_PLAYER    (61 + 26 * 64)   /* horned knight          */
#define TILE_SLIME     (19 +  0 * 64)   /* pink blob              */
#define TILE_SKELETON  ( 9 + 32 * 64)   /* skeleton warrior       */
#define TILE_SKULL     (25 + 32 * 64)   /* floating skull         */
#define TILE_PBULLET   (43 + 25 * 64)   /* purple sparkle         */
#define TILE_EBOLT     (55 + 26 * 64)   /* cyan bolt (slime)      */
#define TILE_EDART     (14 + 23 * 64)   /* red dart (skeleton)    */
#define TILE_EFIRE     (50 + 24 * 64)   /* fireball (skull)       */
#define TILE_BLOOD     (30 + 23 * 64)   /* dark red pool          */
#define TILE_BOOM      (40 + 23 * 64)   /* orange explosion       */
#define TILE_WALL      (15 + 14 * 64)   /* dark stone brick (+4 variants) */
#define TILE_FLOOR     ( 0 +  4 * 64)   /* beige speckle (+ variants)     */

static const int DropTiles[] = {
    26 + 93 * 64, 14 + 81 * 64, 33 + 85 * 64, 36 + 85 * 64,
    16 + 92 * 64, 61 + 84 * 64,  1 + 92 * 64,
};
#define N_DROP_TILES (sizeof(DropTiles) / sizeof(DropTiles[0]))

static const int FloorTiles[] = { 0 + 4 * 64, 3 + 4 * 64, 5 + 4 * 64 };
#define N_FLOOR_TILES (sizeof(FloorTiles) / sizeof(FloorTiles[0]))

/* ------------------------------------------------------------------ */
/* Heap-resident types                                                 */
/* ------------------------------------------------------------------ */

typedef enum {
    K_WALL, K_ENEMY, K_BULLET, K_BLOOD, K_DROP, K_BOOM, K_PLAYER
} Kind;

/* Payload of every entity object.  Scalars only -- no pointers -- so
 * the conservative GC scan never mistakes game data for a reference.
 * Field usage depends on kind (see UpdateEntities/DrawWorld). */
typedef struct {
    int   kind;
    int   subtype;    /* enemy type, or bullet owner (0=player, 1=enemy) */
    float x, y;       /* center position, world pixels */
    float vx, vy;     /* velocity (bullets, droplets) */
    float r;          /* collision radius */
    float t;          /* age */
    float t2;         /* shoot cooldown (enemies/player), life (droplets) */
    float homeX, homeY; /* patrol/orbit origin (skull) */
    float phase;      /* patrol direction (+-1) or orbit angle (skull) */
    float dir;        /* orbit direction (skull) */
    int   hp;
    int   tile;       /* sprite tile index */
    int   dead;       /* set during update, unlinked in RemoveDead() */
    float rot;        /* draw rotation (bullets/blood); aim angle (player) */
    float scale;      /* draw scale */
    float flash;      /* hit-flash timer (enemies) */
} Entity;

/* Payload of the assets object: the raylib texture handle itself lives
 * on the GC heap (the GPU texture is owned by raylib/GL as usual). */
typedef struct {
    Texture2D sheet;
    int tile;         /* tile size in px (32) */
    int cols;         /* tiles per row (64) */
} Assets;

/* Payload of the root game object. */
typedef struct {
    Object *entities; /* Array object holding every entity Object* */
    Object *player;   /* player Entity object (not in the array) */
    Object *assets;   /* Assets object */
    int mapW, mapH;   /* world size in tiles */
    int kills, hitsTaken, shots;
    unsigned gcCount;
    size_t lastReclaimed;
    float spawnTimer;
    float time;
    size_t hist[HIST];   /* heap-usage samples for the viz graph */
    size_t histGc[HIST]; /* 1 on samples taken right after a GC */
    int histHead, histCount;
} Game;

/* ------------------------------------------------------------------ */
/* Globals                                                             */
/* ------------------------------------------------------------------ */

static Object *g_game;              /* the one and only GC root */
static size_t g_gcLimit = 128 * 1024; /* soft limit: GC above this */
static int g_showViz = 0;

static Game *GetGame(void) { return (Game *)ObjectData(g_game); }

static float RandF(void) { return (float)GetRandomValue(0, 10000) / 10000.0f; }
static float ClampF(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* ------------------------------------------------------------------ */
/* Entity array (a heap Array object referenced by Game)               */
/* ------------------------------------------------------------------ */

static size_t ArrayCap(const Array *a) {
    return (a->obj.size - sizeof(size_t)) / sizeof(uintptr_t);
}

/* Appends an object to the entity array, growing the array (on the
 * heap) when full.  The old array becomes garbage for the next GC.
 * Callers must not hold an Array* across this call. */
static void EntAdd(Game *g, Object *o) {
    Array *a = (Array *)g->entities;
    if (a->length >= ArrayCap(a)) {
        size_t newCap = ArrayCap(a) * 2;
        Array *na = AllocArray(newCap);
        if (!na) return; /* 200 MB heap: effectively impossible */
        memcpy(na->items, a->items, a->length * sizeof(uintptr_t));
        na->length = a->length;
        g->entities = (Object *)na;
        a = na;
    }
    a->items[a->length++] = (uintptr_t)o;
}

/* Guarantees room for `extra` more appends without growing mid-frame
 * (growth while iterating would move the array; all loops re-fetch
 * g->entities anyway, but this keeps the common case stable). */
static void EnsureHeadroom(Game *g, size_t extra) {
    Array *a = (Array *)g->entities;
    if (ArrayCap(a) - a->length >= extra) return;
    size_t newCap = ArrayCap(a);
    while (newCap - a->length < extra) newCap *= 2;
    Array *na = AllocArray(newCap);
    if (!na) return;
    memcpy(na->items, a->items, a->length * sizeof(uintptr_t));
    na->length = a->length;
    g->entities = (Object *)na; /* old array -> garbage */
}

/* Unlinks dead entities by compacting the array and zeroing the tail
 * slots, so the collector no longer sees references to them. */
static void RemoveDead(Game *g) {
    Array *a = (Array *)g->entities;
    size_t w = 0;
    for (size_t i = 0; i < a->length; i++) {
        uintptr_t it = a->items[i];
        Entity *e = (Entity *)ObjectData((Object *)it);
        if (!e->dead) a->items[w++] = it;
    }
    for (size_t i = w; i < a->length; i++) a->items[i] = 0;
    a->length = w;
}

static int CountKind(Game *g, int kind) {
    Array *a = (Array *)g->entities;
    int n = 0;
    for (size_t i = 0; i < a->length; i++) {
        Entity *e = (Entity *)ObjectData((Object *)a->items[i]);
        if (e->kind == kind && !e->dead) n++;
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* Collision helpers                                                   */
/* ------------------------------------------------------------------ */

static int CircleHit(float x1, float y1, float r1, float x2, float y2, float r2) {
    float dx = x2 - x1, dy = y2 - y1, rr = r1 + r2;
    return dx * dx + dy * dy < rr * rr;
}

/* Walls are 32x32 boxes centered on their entity position. */
static int CircleHitsWallBox(float cx, float cy, float cr, float wx, float wy) {
    float nx = ClampF(cx, wx - 16.0f, wx + 16.0f);
    float ny = ClampF(cy, wy - 16.0f, wy + 16.0f);
    float dx = cx - nx, dy = cy - ny;
    return dx * dx + dy * dy < cr * cr;
}

static int HitsWall(Game *g, float x, float y, float r) {
    Array *a = (Array *)g->entities;
    for (size_t i = 0; i < a->length; i++) {
        Entity *e = (Entity *)ObjectData((Object *)a->items[i]);
        if (e->kind == K_WALL && CircleHitsWallBox(x, y, r, e->x, e->y)) return 1;
    }
    return 0;
}

static int OutsideWorld(Game *g, float x, float y) {
    return x < 0 || y < 0 || x > g->mapW * TILE || y > g->mapH * TILE;
}

/* ------------------------------------------------------------------ */
/* Spawning (all entities are heap objects)                            */
/* ------------------------------------------------------------------ */

static Object *NewEntity(Game *g, int kind) {
    /* Between Alloc() and EntAdd() the object is referenced only by a
     * C local; that is safe because no GC can run mid-frame (see the
     * header comment). */
    Object *o = Alloc(sizeof(Entity));
    if (!o) return NULL;
    Entity *e = (Entity *)ObjectData(o);
    e->kind = kind;
    EntAdd(g, o);
    return o;
}

static void SpawnBullet(Game *g, float x, float y, float vx, float vy, int owner, int tile) {
    Object *o = NewEntity(g, K_BULLET);
    if (!o) return;
    Entity *b = (Entity *)ObjectData(o);
    b->subtype = owner;
    b->x = x; b->y = y; b->vx = vx; b->vy = vy;
    b->r = BULLET_R;
    b->tile = tile;
    b->rot = atan2f(vy, vx);
    b->scale = 0.75f;
    if (owner == 0) g->shots++;
}

static void SpawnBoom(Game *g, float x, float y, float scale) {
    Object *o = NewEntity(g, K_BOOM);
    if (!o) return;
    Entity *e = (Entity *)ObjectData(o);
    e->x = x; e->y = y;
    e->tile = TILE_BOOM;
    e->rot = RandF() * 6.2832f;
    e->scale = scale;
}

static void SpawnBlood(Game *g, float x, float y, int drops) {
    Object *o = NewEntity(g, K_BLOOD);
    if (o) {
        Entity *e = (Entity *)ObjectData(o);
        e->x = x + (RandF() - 0.5f) * 16.0f;
        e->y = y + (RandF() - 0.5f) * 16.0f;
        e->tile = TILE_BLOOD;
        e->rot = RandF() * 6.2832f;
        e->scale = 0.9f + RandF() * 0.7f;
    }
    for (int i = 0; i < drops; i++) {
        Object *d = NewEntity(g, K_DROP);
        if (!d) return;
        Entity *p = (Entity *)ObjectData(d);
        float ang = RandF() * 6.2832f;
        float sp = 40.0f + RandF() * 160.0f;
        p->x = x; p->y = y;
        p->vx = cosf(ang) * sp;
        p->vy = sinf(ang) * sp;
        p->tile = DropTiles[GetRandomValue(0, (int)N_DROP_TILES - 1)];
        p->rot = RandF() * 6.2832f;
        p->scale = 0.35f + RandF() * 0.35f;
        p->t2 = 0.35f + RandF() * 0.5f; /* life */
    }
}

static const struct {
    int   hp;
    float patrolSpeed;  /* 0 = orbiting type */
    float shootCd;
    float bulletSpeed;
    int   tile;
    int   bulletTile;
} EnemyType[3] = {
    { 2,  42.0f, 2.5f, 230.0f, TILE_SLIME,    TILE_EBOLT }, /* slime: slow patrol */
    { 3,  78.0f, 1.8f, 300.0f, TILE_SKELETON, TILE_EDART }, /* skeleton: fast patrol */
    { 4,   0.0f, 1.4f, 260.0f, TILE_SKULL,    TILE_EFIRE }, /* skull: circles */
};

static void SpawnEnemy(Game *g, float x, float y, int type) {
    Object *o = NewEntity(g, K_ENEMY);
    if (!o) return;
    Entity *e = (Entity *)ObjectData(o);
    e->subtype = type;
    e->x = x; e->y = y;
    e->homeX = x; e->homeY = y;
    e->r = ENEMY_R;
    e->hp = EnemyType[type].hp;
    e->tile = EnemyType[type].tile;
    if (type == 2) {
        e->phase = RandF() * 6.2832f;          /* orbit angle */
        e->dir = RandF() < 0.5f ? -1.0f : 1.0f;
    } else {
        e->phase = RandF() < 0.5f ? -1.0f : 1.0f; /* patrol direction */
    }
    e->t2 = RandF() * EnemyType[type].shootCd; /* initial cooldown jitter */
}

/* ------------------------------------------------------------------ */
/* Map generation                                                      */
/* ------------------------------------------------------------------ */

static void AddWall(Game *g, int tx, int ty) {
    Object *o = NewEntity(g, K_WALL);
    if (!o) return;
    Entity *e = (Entity *)ObjectData(o);
    e->x = tx * TILE + TILE / 2.0f;
    e->y = ty * TILE + TILE / 2.0f;
    e->r = 16.0f;
    e->tile = TILE_WALL + GetRandomValue(0, 4); /* brick variants */
}

static void GenerateMap(Game *g) {
    int W = g->mapW, H = g->mapH;
    int cx = W / 2, cy = H / 2;
    for (int x = 0; x < W; x++) { AddWall(g, x, 0); AddWall(g, x, H - 1); }
    for (int y = 1; y < H - 1; y++) { AddWall(g, 0, y); AddWall(g, W - 1, y); }
    /* a bunch of small random wall blobs (drunkard walks) */
    for (int b = 0; b < 26; b++) {
        int tx = 2 + GetRandomValue(0, W - 5);
        int ty = 2 + GetRandomValue(0, H - 5);
        int len = 2 + GetRandomValue(0, 3);
        for (int i = 0; i < len; i++) {
            if (abs(tx - cx) <= 3 && abs(ty - cy) <= 3) break; /* keep spawn clear */
            AddWall(g, tx, ty);
            int d = GetRandomValue(0, 3);
            if (d == 0) tx++; else if (d == 1) tx--;
            else if (d == 2) ty++; else ty--;
            if (tx < 1 || tx >= W - 1 || ty < 1 || ty >= H - 1) break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Update                                                              */
/* ------------------------------------------------------------------ */

static void DamageEnemy(Game *g, Entity *e, float hx, float hy) {
    e->hp -= 1;
    e->flash = 0.12f;
    SpawnBlood(g, hx, hy, 4 + GetRandomValue(0, 2));
    if (e->hp <= 0) {
        e->dead = 1;
        g->kills++;
        SpawnBoom(g, e->x, e->y, 1.8f);
        SpawnBlood(g, e->x, e->y, 8);
    }
}

static void UpdateBullet(Game *g, Entity *b, float dt) {
    b->t += dt;
    b->x += b->vx * dt;
    b->y += b->vy * dt;
    if (b->t > BULLET_LIFE || OutsideWorld(g, b->x, b->y)) { b->dead = 1; return; }
    if (HitsWall(g, b->x, b->y, b->r)) {
        SpawnBoom(g, b->x, b->y, 0.9f);
        b->dead = 1;
        return;
    }
    /* every bullet hurts enemies -- friendly fire is allowed */
    Array *a = (Array *)g->entities;
    for (size_t i = 0; i < a->length; i++) {
        Entity *o = (Entity *)ObjectData((Object *)a->items[i]);
        if (o->kind == K_ENEMY && !o->dead &&
            CircleHit(b->x, b->y, b->r, o->x, o->y, o->r)) {
            DamageEnemy(g, o, b->x, b->y);
            b->dead = 1;
            return;
        }
    }
    /* enemy bullets that reach the player just explode: infinite life */
    if (b->subtype == 1) {
        Entity *p = (Entity *)ObjectData(g->player);
        if (CircleHit(b->x, b->y, b->r, p->x, p->y, p->r)) {
            SpawnBoom(g, b->x, b->y, 0.7f);
            g->hitsTaken++;
            b->dead = 1;
        }
    }
}

static void UpdateEnemy(Game *g, Entity *e, float dt) {
    e->t += dt;
    if (e->flash > 0) e->flash -= dt;
    if (e->t2 > 0) e->t2 -= dt;

    Entity *p = (Entity *)ObjectData(g->player);
    float dx = p->x - e->x, dy = p->y - e->y;
    float dist = sqrtf(dx * dx + dy * dy);

    switch (e->subtype) {
    case 0: /* slime: slow left-right patrol */
    case 1: /* skeleton: faster left-right patrol */
    {
        float sp = EnemyType[e->subtype].patrolSpeed;
        float nx = e->x + e->phase * sp * dt;
        if (HitsWall(g, nx, e->y, e->r)) e->phase = -e->phase;
        else e->x = nx;
        break;
    }
    case 2: /* skull: makes circles around its spawn point */
    {
        float ang = e->phase + e->dir * 1.1f * dt;
        float nx = e->homeX + cosf(ang) * 52.0f;
        float ny = e->homeY + sinf(ang) * 52.0f;
        if (HitsWall(g, nx, ny, e->r)) e->dir = -e->dir;
        else { e->phase = ang; e->x = nx; e->y = ny; }
        break;
    }
    }

    /* shoot at the player (with random spread + cooldown jitter) */
    if (dist < ENEMY_SIGHT && e->t2 <= 0) {
        float ang = atan2f(dy, dx) + (RandF() - 0.5f) * 0.44f;
        float sp = EnemyType[e->subtype].bulletSpeed;
        SpawnBullet(g, e->x, e->y, cosf(ang) * sp, sinf(ang) * sp, 1,
                    EnemyType[e->subtype].bulletTile);
        e->t2 = EnemyType[e->subtype].shootCd * (0.7f + RandF() * 0.6f);
    }
}

static void UpdateEntities(Game *g, float dt) {
    size_t n = ((Array *)g->entities)->length; /* appends this frame wait */
    for (size_t i = 0; i < n; i++) {
        Array *a = (Array *)g->entities;       /* re-fetch: may have grown */
        if (i >= a->length) break;
        Entity *e = (Entity *)ObjectData((Object *)a->items[i]);
        switch (e->kind) {
        case K_WALL:
            break;
        case K_ENEMY:
            UpdateEnemy(g, e, dt);
            break;
        case K_BULLET:
            UpdateBullet(g, e, dt);
            break;
        case K_BLOOD:
            e->t += dt;
            if (e->t > BLOOD_LIFE) e->dead = 1;
            break;
        case K_DROP:
            e->t += dt;
            e->x += e->vx * dt;
            e->y += e->vy * dt;
            e->vx -= e->vx * 4.0f * dt; /* drag */
            e->vy -= e->vy * 4.0f * dt;
            if (e->t > e->t2) e->dead = 1;
            break;
        case K_BOOM:
            e->t += dt;
            if (e->t > BOOM_LIFE) e->dead = 1;
            break;
        default:
            break;
        }
    }
}

static void UpdatePlayer(Game *g, float dt, Camera2D cam) {
    Entity *p = (Entity *)ObjectData(g->player);
    float mx = 0.0f, my = 0.0f;
    if (IsKeyDown(KEY_W)) my -= 1.0f;
    if (IsKeyDown(KEY_S)) my += 1.0f;
    if (IsKeyDown(KEY_A)) mx -= 1.0f;
    if (IsKeyDown(KEY_D)) mx += 1.0f;
    float len = sqrtf(mx * mx + my * my);
    if (len > 0.0f) { mx /= len; my /= len; }
    /* per-axis movement so walls block sliding along them */
    float nx = p->x + mx * PLAYER_SPEED * dt;
    if (!HitsWall(g, nx, p->y, p->r)) p->x = nx;
    float ny = p->y + my * PLAYER_SPEED * dt;
    if (!HitsWall(g, p->x, ny, p->r)) p->y = ny;

    Vector2 m = GetScreenToWorld2D(GetMousePosition(), cam);
    p->rot = atan2f(m.y - p->y, m.x - p->x); /* aim angle */

    if (p->t2 > 0) p->t2 -= dt;
    if (IsMouseButtonDown(MOUSE_BUTTON_LEFT) && p->t2 <= 0) {
        float ang = p->rot;
        float sx = p->x + cosf(ang) * 18.0f;
        float sy = p->y + sinf(ang) * 18.0f;
        if (HitsWall(g, sx, sy, BULLET_R)) { sx = p->x; sy = p->y; }
        SpawnBullet(g, sx, sy, cosf(ang) * PLAYER_BULLET_SPEED,
                    sinf(ang) * PLAYER_BULLET_SPEED, 0, TILE_PBULLET);
        p->t2 = SHOOT_CD;
    }
}

static void SpawnTick(Game *g, float dt) {
    g->spawnTimer -= dt;
    if (g->spawnTimer > 0) return;
    g->spawnTimer = 1.5f;
    if (CountKind(g, K_ENEMY) >= MAX_ENEMIES) return;
    Entity *p = (Entity *)ObjectData(g->player);
    for (int tries = 0; tries < 24; tries++) {
        float x = TILE + RandF() * (g->mapW * TILE - 2 * TILE);
        float y = TILE + RandF() * (g->mapH * TILE - 2 * TILE);
        float dx = x - p->x, dy = y - p->y;
        if (dx * dx + dy * dy < 150.0f * 150.0f) continue; /* not on top of player */
        if (HitsWall(g, x, y, ENEMY_R + 2.0f)) continue;
        SpawnEnemy(g, x, y, GetRandomValue(0, 2));
        return;
    }
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

static void DrawTile(Assets *a, int tile, float x, float y, float scale,
                     float rot, Color tint, int flipX) {
    Rectangle src = {
        (float)(tile % a->cols) * (float)a->tile,
        (float)(tile / a->cols) * (float)a->tile,
        (float)a->tile, (float)a->tile
    };
    if (flipX) src.width = -src.width;
    Rectangle dst = { x, y, a->tile * scale, a->tile * scale };
    Vector2 org = { a->tile * scale * 0.5f, a->tile * scale * 0.5f };
    DrawTexturePro(a->sheet, src, dst, org, rot, tint);
}

static float BulletRotOffset(int tile) {
    if (tile == TILE_EDART) return -0.7f; /* dart sprite points up-right */
    return 0.0f;
}

static void DrawWorld(Game *g, Camera2D cam) {
    Assets *assets = (Assets *)ObjectData(g->assets);
    float halfW = WIN_W * 0.5f / cam.zoom, halfH = WIN_H * 0.5f / cam.zoom;
    int tx0 = (int)((cam.target.x - halfW) / TILE) - 1;
    int tx1 = (int)((cam.target.x + halfW) / TILE) + 1;
    int ty0 = (int)((cam.target.y - halfH) / TILE) - 1;
    int ty1 = (int)((cam.target.y + halfH) / TILE) + 1;
    if (tx0 < 0) tx0 = 0;
    if (ty0 < 0) ty0 = 0;
    if (tx1 > g->mapW - 1) tx1 = g->mapW - 1;
    if (ty1 > g->mapH - 1) ty1 = g->mapH - 1;

    /* floor */
    for (int ty = ty0; ty <= ty1; ty++) {
        for (int tx = tx0; tx <= tx1; tx++) {
            unsigned h = (unsigned)(tx * 73856093u) ^ (unsigned)(ty * 19349663u);
            int tile = FloorTiles[h % N_FLOOR_TILES];
            DrawTile(assets, tile, tx * TILE + 16.0f, ty * TILE + 16.0f,
                     1.0f, 0.0f, WHITE, 0);
        }
    }

    Array *a = (Array *)g->entities;
    size_t n = a->length;

    /* blood pools (on the ground) */
    for (size_t i = 0; i < n; i++) {
        Entity *e = (Entity *)ObjectData((Object *)a->items[i]);
        if (e->kind != K_BLOOD) continue;
        float k = e->t / BLOOD_LIFE;
        float alpha = k < 0.7f ? 1.0f : 1.0f - (k - 0.7f) / 0.3f;
        DrawTile(assets, e->tile, e->x, e->y, e->scale, e->rot,
                 Fade(WHITE, ClampF(alpha, 0.0f, 1.0f)), 0);
    }
    /* walls */
    for (size_t i = 0; i < n; i++) {
        Entity *e = (Entity *)ObjectData((Object *)a->items[i]);
        if (e->kind != K_WALL) continue;
        DrawTile(assets, e->tile, e->x, e->y, 1.0f, 0.0f, WHITE, 0);
    }
    /* blood droplets */
    for (size_t i = 0; i < n; i++) {
        Entity *e = (Entity *)ObjectData((Object *)a->items[i]);
        if (e->kind != K_DROP) continue;
        float alpha = 1.0f - e->t / e->t2;
        DrawTile(assets, e->tile, e->x, e->y, e->scale, e->rot,
                 Fade(WHITE, ClampF(alpha, 0.0f, 1.0f)), 0);
    }
    /* enemies */
    for (size_t i = 0; i < n; i++) {
        Entity *e = (Entity *)ObjectData((Object *)a->items[i]);
        if (e->kind != K_ENEMY) continue;
        int flip = (e->subtype != 2 && e->phase < 0.0f);
        DrawTile(assets, e->tile, e->x, e->y, 1.0f, 0.0f, WHITE, flip);
        if (e->flash > 0.0f) { /* additive hit flash */
            BeginBlendMode(BLEND_ADDITIVE);
            DrawTile(assets, e->tile, e->x, e->y, 1.0f, 0.0f, WHITE, flip);
            EndBlendMode();
        }
    }
    /* player */
    {
        Entity *p = (Entity *)ObjectData(g->player);
        int flip = cosf(p->rot) < 0.0f;
        DrawTile(assets, p->tile, p->x, p->y, 1.0f, 0.0f, WHITE, flip);
    }
    /* bullets */
    for (size_t i = 0; i < n; i++) {
        Entity *e = (Entity *)ObjectData((Object *)a->items[i]);
        if (e->kind != K_BULLET) continue;
        DrawTile(assets, e->tile, e->x, e->y, e->scale,
                 e->rot + BulletRotOffset(e->tile), WHITE, 0);
    }
    /* explosions */
    for (size_t i = 0; i < n; i++) {
        Entity *e = (Entity *)ObjectData((Object *)a->items[i]);
        if (e->kind != K_BOOM) continue;
        float k = e->t / BOOM_LIFE;
        float alpha = 1.0f - k;
        DrawTile(assets, e->tile, e->x, e->y, e->scale * (1.0f + k * 1.2f),
                 e->rot, Fade(WHITE, ClampF(alpha, 0.0f, 1.0f)), 0);
    }
}

static void DrawHud(Game *g) {
    DrawRectangle(8, 8, 700, 78, Fade(BLACK, 0.45f));
    DrawText("WSAD move | mouse aim | hold LMB shoot | TAB heap viz | G force GC | ESC quit",
             16, 14, 16, LIGHTGRAY);
    DrawText(TextFormat("kills %d   enemies %d   shots %d   hits taken %d (infinite life!)",
                        g->kills, CountKind(g, K_ENEMY), g->shots, g->hitsTaken),
             16, 36, 16, WHITE);
    DrawText(TextFormat("heap %zu B / %.0f MB   GC runs %u   last reclaimed %zu B   soft limit %zu B",
                        HeapUsed(), (double)HEAP_BYTES / (1024.0 * 1024.0),
                        g->gcCount, g->lastReclaimed, g_gcLimit),
             16, 58, 16, (Color){120, 220, 140, 255});
    Vector2 m = GetMousePosition();
    DrawCircleLines((int)m.x, (int)m.y, 9, Fade(WHITE, 0.5f));
}

/* ------------------------------------------------------------------ */
/* TAB visualization: half-transparent heap overlay                    */
/* ------------------------------------------------------------------ */

static void VizClearMarks(void) {
    unsigned char *base = HeapBase();
    size_t used = HeapUsed();
    for (Object *o = (Object *)base; (unsigned char *)o < base + used; ) {
        o->marked = false;
        o = (Object *)((unsigned char *)o + sizeof(Object) + o->size);
    }
}

/* Same conservative rule as the collector: any payload word that points
 * at the start of a heap object is a reference. */
static void VizMark(Object *obj) {
    if (!obj || obj->marked) return;
    obj->marked = true;
    uintptr_t *payload = (uintptr_t *)ObjectData(obj);
    size_t words = obj->size / sizeof(uintptr_t);
    for (size_t i = 0; i < words; i++) {
        Object *ref = HeapFindObject((void *)payload[i]);
        if (ref) VizMark(ref);
    }
}

static void DrawHeapViz(Game *g) {
    VizClearMarks();
    VizMark(g_game);

    unsigned char *base = HeapBase();
    size_t used = HeapUsed(), cap = HeapCapacity();
    size_t total = 0, reachable = 0, garbageBytes = 0;
    for (Object *o = (Object *)base; (unsigned char *)o < base + used; ) {
        total++;
        if (o->marked) reachable++;
        else garbageBytes += sizeof(Object) + o->size;
        o = (Object *)((unsigned char *)o + sizeof(Object) + o->size);
    }

    const Color cReach = { 60, 200, 90, 255 };
    const Color cGarb  = { 220, 70, 70, 255 };
    const Color cFree  = { 55, 55, 68, 255 };

    /* half-transparent backdrop: the game stays visible behind */
    DrawRectangle(0, 0, WIN_W, WIN_H, Fade(BLACK, 0.55f));
    DrawRectangle(24, 24, WIN_W - 48, WIN_H - 48, Fade((Color){16, 16, 24, 255}, 0.88f));
    DrawRectangleLines(24, 24, WIN_W - 48, WIN_H - 48, Fade(SKYBLUE, 0.8f));

    int x = 44, y = 40;
    DrawText("HEAP VISUALIZATION   (TAB close, G force GC)", x, y, 24, WHITE);
    y += 34;
    DrawText(TextFormat("capacity %.1f MB   used %zu B   free %zu B",
                        (double)cap / (1024.0 * 1024.0), used, cap - used),
             x, y, 18, LIGHTGRAY); y += 24;
    DrawText(TextFormat("objects %zu   reachable %zu   garbage %zu (%.1f KB)",
                        total, reachable, total - reachable, (double)garbageBytes / 1024.0),
             x, y, 18, LIGHTGRAY); y += 24;
    DrawText(TextFormat("roots 1 (g_game)   GC runs %u   last reclaimed %zu B   soft limit %zu B",
                        g->gcCount, g->lastReclaimed, g_gcLimit),
             x, y, 18, LIGHTGRAY); y += 32;

    /* heap bar -- zoomed to the used region so small objects are visible */
    size_t view = used + used / 2 + 64 * 1024;
    if (view > cap) view = cap;
    int bx = x, by = y + 20, bw = WIN_W - 88, bh = 56;
    DrawText(TextFormat("heap buffer, first %zu B of %zu B (block width ~ object size)",
                        view, cap), bx, by - 20, 16, GRAY);
    DrawRectangle(bx, by, bw, bh, cFree);
    float sc = (float)bw / (float)view;
    for (Object *o = (Object *)base; (unsigned char *)o < base + used; ) {
        size_t off = (size_t)((unsigned char *)o - base);
        size_t sz = sizeof(Object) + o->size;
        int w = (int)(sz * sc);
        if (w < 1) w = 1;
        DrawRectangle(bx + (int)(off * sc), by, w > 1 ? w - 1 : 1, bh,
                      o->marked ? cReach : cGarb);
        o = (Object *)((unsigned char *)o + sz);
    }
    DrawRectangleLines(bx, by, bw, bh, GRAY);
    y = by + bh + 10;

    DrawRectangle(x, y, 14, 14, cReach);
    DrawText("reachable from root", x + 20, y, 16, LIGHTGRAY);
    DrawRectangle(x + 230, y, 14, 14, cGarb);
    DrawText("unreachable garbage (reclaimed at next GC)", x + 250, y, 16, LIGHTGRAY);
    DrawRectangle(x + 700, y, 14, 14, cFree);
    DrawText("free", x + 720, y, 16, LIGHTGRAY);
    y += 30;

    /* usage history graph */
    DrawText(TextFormat("heap usage per frame, last %d frames (yellow line = GC run)", HIST),
             x, y, 16, GRAY);
    y += 20;
    int gx = x, gy = y, gw = bw;
    int gh = (WIN_H - 24 - 14) - gy;
    if (gh < 60) gh = 60;
    DrawRectangle(gx, gy, gw, gh, Fade((Color){40, 40, 52, 255}, 0.9f));
    size_t maxV = 1;
    for (int i = 0; i < g->histCount; i++)
        if (g->hist[i] > maxV) maxV = g->hist[i];
    maxV += maxV / 10;
    int n = g->histCount;
    int prevX = -1, prevY = -1;
    for (int i = 0; i < n; i++) {
        size_t idx = (size_t)((g->histHead + HIST - g->histCount + i) % HIST);
        int px = gx + (int)((double)i / (HIST - 1) * (gw - 1));
        int py = gy + gh - 1 - (int)((double)g->hist[idx] / (double)maxV * (gh - 2));
        if (prevX >= 0)
            DrawLineEx((Vector2){(float)prevX, (float)prevY},
                       (Vector2){(float)px, (float)py}, 1.5f, SKYBLUE);
        prevX = px; prevY = py;
    }
    for (int i = 0; i < n; i++) {
        size_t idx = (size_t)((g->histHead + HIST - g->histCount + i) % HIST);
        if (!g->histGc[idx]) continue;
        int px = gx + (int)((double)i / (HIST - 1) * (gw - 1));
        DrawLine(px, gy, px, gy + gh - 1, Fade(YELLOW, 0.5f));
    }
    DrawRectangleLines(gx, gy, gw, gh, GRAY);

    VizClearMarks(); /* leave the heap the way the collector expects */
}

/* ------------------------------------------------------------------ */
/* Init / cleanup                                                      */
/* ------------------------------------------------------------------ */

static const char *PickSheet(const char *arg) {
    static const char *cands[4];
    int n = 0;
    if (arg) cands[n++] = arg;
    cands[n++] = "sprites/spriesheet.png";
    cands[n++] = "demo/sprites/spriesheet.png";
    cands[n++] = "../demo/sprites/spriesheet.png";
    for (int i = 0; i < n; i++)
        if (FileExists(cands[i])) return cands[i];
    return NULL;
}

static int InitGame(const char *sheetPath) {
    HeapInit(HEAP_BYTES);
    g_game = Alloc(sizeof(Game));
    if (!g_game) { fprintf(stderr, "out of heap at init\n"); return 0; }
    RegisterRoot(&g_game);

    Game *g = GetGame();
    g->mapW = MAP_W;
    g->mapH = MAP_H;

    g->assets = Alloc(sizeof(Assets));
    Assets *a = (Assets *)ObjectData(g->assets);
    a->tile = TILE;
    a->cols = 64;
    a->sheet = LoadTexture(sheetPath);
    if (a->sheet.id == 0) {
        fprintf(stderr, "failed to load sprite sheet: %s\n", sheetPath);
        return 0;
    }

    g->entities = (Object *)AllocArray(256);
    ((Array *)g->entities)->length = 0; /* empty; capacity comes from the header */

    g->player = Alloc(sizeof(Entity));
    Entity *p = (Entity *)ObjectData(g->player);
    p->kind = K_PLAYER;
    p->x = g->mapW * TILE / 2.0f;
    p->y = g->mapH * TILE / 2.0f;
    p->r = PLAYER_R;
    p->tile = TILE_PLAYER;

    GenerateMap(g);
    g->spawnTimer = 2.0f;
    return 1;
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

int main(int argc, char **argv) {
    const char *sheetArg = NULL, *shotPath = NULL;
    long frames = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--gc-limit") && i + 1 < argc)
            g_gcLimit = (size_t)atol(argv[++i]) * 1024;
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc)
            frames = atol(argv[++i]);
        else if (!strcmp(argv[i], "--screenshot") && i + 1 < argc)
            shotPath = argv[++i];
        else if (!strcmp(argv[i], "--sheet") && i + 1 < argc)
            sheetArg = argv[++i];
        else {
            fprintf(stderr, "usage: %s [--gc-limit KB] [--frames N] [--screenshot PATH] [--sheet PATH]\n",
                    argv[0]);
            return 1;
        }
    }

    const char *sheet = PickSheet(sheetArg);
    if (!sheet) {
        fprintf(stderr, "sprite sheet not found (try --sheet PATH)\n");
        return 1;
    }

    SetTraceLogLevel(LOG_WARNING);
    InitWindow(WIN_W, WIN_H, "simple-gc bullet hell - everything on the GC heap");
    if (!IsWindowReady()) {
        fprintf(stderr, "could not open a window (GL context failed)\n");
        return 1;
    }
    SetTargetFPS(60);

    if (!InitGame(sheet)) {
        CloseWindow();
        return 1;
    }
    printf("heap: %.0f MB, soft GC limit: %zu KB, sheet: %s\n",
           (double)HEAP_BYTES / (1024.0 * 1024.0), g_gcLimit / 1024, sheet);
    printf("controls: WSAD move, mouse aim, hold LMB shoot, TAB heap viz, G force GC, ESC quit\n");

    Camera2D cam = { 0 };
    cam.zoom = 1.0f;
    long frame = 0;

    while (!WindowShouldClose() && (!frames || frame < frames)) {
        float dt = GetFrameTime();
        if (dt > 0.1f) dt = 0.1f;

        /* --- safe point: no payload pointers are held yet --- */
        int gcHappened = 0;
        if (IsKeyPressed(KEY_G) || HeapUsed() > g_gcLimit) {
            size_t before = HeapUsed();
            GarbageCollect();     /* moves objects: re-fetch everything after */
            Game *g0 = GetGame();
            g0->gcCount++;
            g0->lastReclaimed = before - HeapUsed();
            gcHappened = 1;
        }

        Game *g = GetGame();         /* fetch AFTER any GC */
        EnsureHeadroom(g, 256);

        /* camera follows the player, clamped to the world */
        {
            Entity *p = (Entity *)ObjectData(g->player);
            float worldW = g->mapW * (float)TILE, worldH = g->mapH * (float)TILE;
            float halfW = WIN_W * 0.5f / cam.zoom, halfH = WIN_H * 0.5f / cam.zoom;
            float tx = worldW > 2 * halfW ? ClampF(p->x, halfW, worldW - halfW) : worldW * 0.5f;
            float ty = worldH > 2 * halfH ? ClampF(p->y, halfH, worldH - halfH) : worldH * 0.5f;
            cam.target = (Vector2){ tx, ty };
            cam.offset = (Vector2){ WIN_W * 0.5f, WIN_H * 0.5f };
        }

        UpdatePlayer(g, dt, cam);
        UpdateEntities(g, dt);
        SpawnTick(g, dt);
        RemoveDead(g);

        /* one history sample per frame for the viz graph */
        g->hist[g->histHead] = HeapUsed();
        g->histGc[g->histHead] = gcHappened ? 1u : 0u;
        g->histHead = (g->histHead + 1) % HIST;
        if (g->histCount < HIST) g->histCount++;
        g->time += dt;

        if (IsKeyPressed(KEY_TAB)) g_showViz = !g_showViz;

        BeginDrawing();
        ClearBackground((Color){24, 24, 32, 255});
        BeginMode2D(cam);
        DrawWorld(g, cam);
        EndMode2D();
        DrawHud(g);
        if (g_showViz) DrawHeapViz(g);
        if (shotPath && frames && frame == frames - 1) TakeScreenshot(shotPath);
        EndDrawing();
        frame++;
    }

    {
        Game *g = GetGame();
        printf("exit: kills %d, shots %d, GC runs %u, heap used %zu B\n",
               g->kills, g->shots, g->gcCount, HeapUsed());
        UnloadTexture(((Assets *)ObjectData(g->assets))->sheet);
    }
    UnregisterRoot(&g_game);
    HeapShutdown();
    CloseWindow();
    return 0;
}

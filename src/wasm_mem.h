#ifndef MP4SPLIT_WASM_MEM_H
#define MP4SPLIT_WASM_MEM_H

#include <stddef.h>
#include <stdint.h>

#if defined(__wasm__)

/* Freestanding memory helpers required by clang -target wasm32 -nostdlib */
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);

extern unsigned char __heap_base;

typedef struct {
    uintptr_t base;
    uintptr_t top;
    uintptr_t cap;
} Mp4Arena;

static inline void arena_init(Mp4Arena *a) {
    uintptr_t b = ((uintptr_t)&__heap_base + 7u) & ~(uintptr_t)7u;
    size_t pages = __builtin_wasm_memory_size(0);
    a->base = b;
    a->top = b;
    a->cap = pages * 65536u;
}

static inline size_t arena_mark(const Mp4Arena *a) {
    return (size_t)(a->top - a->base);
}

static inline void arena_reset_to(Mp4Arena *a, size_t mark) {
    if (a->base + mark <= a->cap) {
        a->top = a->base + mark;
    }
}

static inline void *arena_alloc(Mp4Arena *a, size_t size) {
    if (a->base == 0) arena_init(a);
    if (size == 0) size = 1;
    if (size > (size_t)-8) return NULL;
    size_t aligned = (size + 7u) & ~(size_t)7u;
    if (aligned > (size_t)UINT32_MAX - (size_t)(a->top - a->base)) return NULL;
    uintptr_t next = a->top + aligned;
    if (next < a->top) return NULL;
    if (next > a->cap) {
        size_t need = (size_t)(next - a->cap);
        size_t pages = (need + 65535u) / 65536u;
        size_t prev = __builtin_wasm_memory_grow(0, pages);
        if (prev == (size_t)-1) return NULL;
        a->cap = (prev + pages) * 65536u;
        if (next > a->cap) return NULL;
    }
    void *ptr = (void *)a->top;
    a->top = next;
    return ptr;
}

static inline void arena_destroy(Mp4Arena *a) {
    if (a->base != 0) a->top = a->base;
}

#else /* Native host build (for CLI testing with ASan/UBSan) */

#include <stdlib.h>
#include <string.h>

typedef struct ArenaNode {
    struct ArenaNode *prev;
    size_t mark_id;
    /* payload follows, aligned */
} ArenaNode;

typedef struct {
    ArenaNode *tail;
    size_t count;
} Mp4Arena;

static inline void arena_init(Mp4Arena *a) {
    a->tail = NULL;
    a->count = 0;
}

static inline size_t arena_mark(const Mp4Arena *a) {
    return a->count;
}

static inline void arena_reset_to(Mp4Arena *a, size_t mark) {
    while (a->tail && a->tail->mark_id > mark) {
        ArenaNode *prev = a->tail->prev;
        free(a->tail);
        a->tail = prev;
    }
    a->count = mark;
}

static inline void *arena_alloc(Mp4Arena *a, size_t size) {
    if (size == 0) size = 1;
    size_t hdr = (sizeof(ArenaNode) + 15u) & ~(size_t)15u;
    if (size > SIZE_MAX - hdr) return NULL;
    unsigned char *raw = (unsigned char *)malloc(hdr + size);
    if (!raw) return NULL;
    ArenaNode *n = (ArenaNode *)raw;
    n->prev = a->tail;
    n->mark_id = ++a->count;
    a->tail = n;
    return raw + hdr;
}

static inline void arena_destroy(Mp4Arena *a) {
    arena_reset_to(a, 0);
}

#endif /* __wasm__ */

static inline void *arena_calloc(Mp4Arena *a, size_t count, size_t elem_size) {
    if (elem_size != 0 && count > (size_t)UINT32_MAX / elem_size) return NULL;
    size_t total = count * elem_size;
    void *p = arena_alloc(a, total);
    if (p) memset(p, 0, total);
    return p;
}

#endif /* MP4SPLIT_WASM_MEM_H */

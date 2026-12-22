#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* Optional per-title spares. A plain size match cannot distinguish a
   reservation from an interrupted capture. Both tags must match. */
typedef struct {
    char magic[8];
    uint32_t title, slot, mb, inverse;
} ReserveTag;
_Static_assert(sizeof(ReserveTag) == 24, "reserve tag layout");

static inline bool reserve_valid(const ReserveTag *a, const ReserveTag *b, uint32_t title,
                                 uint32_t slot, uint64_t bytes)
{
    return title && slot < 2 && !memcmp(a->magic, "R3DPOOL1", 8) && !memcmp(a,b,sizeof(*a)) &&
           a->title == title && a->slot == slot && a->mb >= 16 && a->mb <= 512 &&
           a->inverse == ~a->mb && bytes == ((uint64_t)a->mb << 20);
}

static inline bool reserve_partial(uint64_t bytes, bool lite)
{
    return bytes >= ((lite ? 16ull : 128ull) << 20) && bytes <= (1024ull << 20) &&
           !(bytes & ((1u << 20) - 1));
}

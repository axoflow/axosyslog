/*
 * Copyright (c) 2026 Axoflow
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * As an additional exemption you are allowed to compile & link against the
 * OpenSSL libraries as published by the OpenSSL project. See the file
 * COPYING for details.
 *
 */

#ifndef SWAR_H_INCLUDED
#define SWAR_H_INCLUDED

#include "syslog-ng.h"
#include <string.h>

/*
 * SWAR (SIMD within a register): look at 8 bytes at a time in a guint64, in portable C.
 *
 * The swar_*_bytes() functions return a mask with the high bit set in the bytes that match. A borrow may also set it
 * in some bytes after the first match, so the mask is exact on whether there is a match at all, and its lowest set bit
 * is the first match: swar_first_byte() turns that into an offset. swar_load() reads the bytes as little endian, so
 * the lowest bit belongs to the first byte on big endian CPUs too.
 */

#define SWAR_ONES  G_GUINT64_CONSTANT(0x0101010101010101)
#define SWAR_HIGHS G_GUINT64_CONSTANT(0x8080808080808080)

/* the 8 bytes at p, which need not be aligned */
static inline guint64
swar_load(const void *p)
{
  guint64 word;

  memcpy(&word, p, sizeof(word));
  return GUINT64_FROM_LE(word);
}

/* c in all 8 bytes, the second argument of swar_equal_bytes() and swar_less_bytes() */
static inline guint64
swar_broadcast(guchar c)
{
  return SWAR_ONES * c;
}

static inline guint64
swar_zero_bytes(guint64 word)
{
  return (word - SWAR_ONES) & ~word & SWAR_HIGHS;
}

/* the bytes equal to c, given as swar_broadcast(c) */
static inline guint64
swar_equal_bytes(guint64 word, guint64 broadcast_c)
{
  return swar_zero_bytes(word ^ broadcast_c);
}

/* the bytes below limit, given as swar_broadcast(limit); limit must be at most 128, and 0 matches no byte */
static inline guint64
swar_less_bytes(guint64 word, guint64 broadcast_limit)
{
  return (word - broadcast_limit) & ~word & SWAR_HIGHS;
}

/* the offset of the first matching byte, mask must not be 0 */
static inline gint
swar_first_byte(guint64 mask)
{
  return __builtin_ctzll(mask) >> 3;
}

#endif

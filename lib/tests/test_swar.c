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

#include <criterion/criterion.h>

#include "swar.h"

/* the offset of the first byte of bytes[] that matches, or -1 */
static gint
_first_equal(const guchar *bytes, guchar c)
{
  for (gint i = 0; i < 8; i++)
    if (bytes[i] == c)
      return i;
  return -1;
}

static gint
_first_less(const guchar *bytes, guchar limit)
{
  for (gint i = 0; i < 8; i++)
    if (bytes[i] < limit)
      return i;
  return -1;
}

static void
_assert_mask(guint64 mask, gint expected_first, const guchar *bytes)
{
  if (expected_first < 0)
    {
      cr_assert_eq(mask, 0, "false match in %02x %02x %02x %02x %02x %02x %02x %02x",
                   bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7]);
      return;
    }
  cr_assert_neq(mask, 0, "missed match in %02x %02x %02x %02x %02x %02x %02x %02x",
                bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7]);
  cr_assert_eq(swar_first_byte(mask), expected_first,
               "wrong first match in %02x %02x %02x %02x %02x %02x %02x %02x",
               bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7]);
}

Test(swar, load_reads_the_first_byte_into_the_lowest_bits)
{
  const guchar bytes[] = { 0xff, 1, 2, 3, 4, 5, 6, 7, 8 };

  /* unaligned on purpose */
  guint64 word = swar_load(bytes + 1);
  cr_assert_eq(word, G_GUINT64_CONSTANT(0x0807060504030201));
  cr_assert_eq(swar_first_byte(swar_equal_bytes(word, swar_broadcast(1))), 0);
  cr_assert_eq(swar_first_byte(swar_equal_bytes(word, swar_broadcast(8))), 7);
}

/*
 * Words made of bytes that provoke borrows: 0x00, 0x01, c - 1, c, c + 1, c ^ 0x01 (0x01 after the XOR with c),
 * c ^ 0x80 and the bytes around 0x80. There are 10^8 such words per c: test a deterministic sample against a byte by
 * byte scan.
 */
Test(swar, equal_and_less_match_a_byte_by_byte_scan)
{
  const guchar targets[] = { 0, 1, '\n', '"', ',', 0x7f, 0x80, 0xff };
  const guchar limits[] = { 0, 1, 0x20, 0x7f, 0x80 };
  guint32 seed = 1;

  for (gsize t = 0; t < G_N_ELEMENTS(targets); t++)
    {
      guchar c = targets[t];
      const guchar alphabet[] =
      {
        0x00, 0x01, (guchar) (c - 1), c, (guchar) (c + 1), (guchar) (c ^ 0x01), (guchar) (c ^ 0x80), 0x7f, 0x80, 0x81
      };

      for (gint n = 0; n < 200000; n++)
        {
          guchar bytes[8];
          for (gint i = 0; i < 8; i++)
            {
              seed = seed * 1103515245 + 12345;
              bytes[i] = alphabet[(seed >> 16) % G_N_ELEMENTS(alphabet)];
            }

          guint64 word = swar_load(bytes);
          _assert_mask(swar_equal_bytes(word, swar_broadcast(c)), _first_equal(bytes, c), bytes);
          _assert_mask(swar_zero_bytes(word), _first_equal(bytes, 0), bytes);
          for (gsize l = 0; l < G_N_ELEMENTS(limits); l++)
            _assert_mask(swar_less_bytes(word, swar_broadcast(limits[l])), _first_less(bytes, limits[l]), bytes);
        }
    }
}

/* a single match at every offset, among bytes that a borrow turns into false matches */
Test(swar, single_match_at_every_offset)
{
  for (gint c = 0; c < 256; c++)
    for (gint pos = 0; pos < 8; pos++)
      {
        guchar bytes[8];

        /* c ^ 0x01 is 0x01 after the XOR with c, and 0x00 after a borrow from the byte before it */
        memset(bytes, (guchar) (c ^ 0x01), sizeof(bytes));
        bytes[pos] = c;

        guint64 word = swar_load(bytes);
        _assert_mask(swar_equal_bytes(word, swar_broadcast(c)), _first_equal(bytes, c), bytes);
      }
}

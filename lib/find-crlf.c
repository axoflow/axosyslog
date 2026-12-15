/*
 * Copyright (c) 2002-2012 Balabit
 * Copyright (c) 1998-2012 Balázs Scheidler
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
#include "find-crlf.h"

#include "swar.h"

/**
 * Find the first CR, LF or NUL character in a buffer, the line terminators
 * in syslog traffic. It looks at 8 bytes at a time, see swar.h.
 **/
const gchar *
find_cr_or_lf_or_nul(const gchar *s, gsize n)
{
  const guint64 cr = swar_broadcast('\r');
  const guint64 lf = swar_broadcast('\n');

  for (; n >= sizeof(guint64); s += sizeof(guint64), n -= sizeof(guint64))
    {
      guint64 word = swar_load(s);
      guint64 hits = swar_zero_bytes(word) | swar_equal_bytes(word, cr) | swar_equal_bytes(word, lf);

      if (hits)
        return s + swar_first_byte(hits);
    }

  for (; n > 0; s++, n--)
    {
      if (*s == '\r' || *s == '\n' || *s == '\0')
        return s;
    }
  return NULL;
}

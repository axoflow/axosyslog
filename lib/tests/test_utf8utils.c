/*
 * Copyright (c) 2018 Balabit
 * Copyright (c) 2015 Balázs Scheidler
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
#include <criterion/new/assert.h>
#include "libtest/parameterized.h"

#include "utf8utils.h"

typedef struct _StringValueList
{
  const gchar *str;
  const gchar *expected_escaped_str;
  guint32 unsafe_flags;
  gssize str_len;
} StringValueList;


static StringValueList test_escaped_binary_params[] =
{
  {"", "", 0, -1},
  {"\n", "\\n", 0, -1},
  {"\b \f \n \r \t", "\\b \\f \\n \\r \\t", 0, -1},
  {"\\", "\\\\", 0, -1},
  {"árvíztűrőtükörfúrógép", "árvíztűrőtükörfúrógép", 0, -1},
  {"árvíztűrőtükörfúrógép\n", "árvíztűrőtükörfúrógép\\n", 0, -1},
  {"\x41", "A", 0, -1},
  {"\x7", "\\x07", 0, -1},
  {"\xad", "\\xad", 0, -1},
  {"Á\xadÉ", "Á\\xadÉ", 0, -1},
  {"\xc3\x00\xc1""", "\\xc3", 0, -1},
  {"\"text\"", "\\\"text\\\"", AUTF8_UNSAFE_QUOTE, -1},
  {"'text'", "\\'text\\'", AUTF8_UNSAFE_APOSTROPHE, -1},
  {"\xc3""\xa1 non zero terminated", "\\xc3", 0, 1},
  {"\xc3""\xa1 non zero terminated", "á", 0, 2},
};

StaticParameterizedTest(StringValueList *string_value_list, test_escaped_binary_params, test_utf8utils,
                        test_escaped_binary)
{
  GString *escaped_str = g_string_sized_new(64);

  append_unsafe_utf8_as_escaped_binary(escaped_str, string_value_list->str, string_value_list->str_len,
                                       string_value_list->unsafe_flags);

  cr_assert(eq(str, escaped_str->str, string_value_list->expected_escaped_str),
            "Escaped UTF-8 string is not as expected");
  g_string_free(escaped_str, TRUE);
}


static StringValueList test_escaped_text_params[] =
{
  {"", "", 0, -1},
  {"\n", "\\n", 0, -1},
  {"\b \f \n \r \t", "\\b \\f \\n \\r \\t", 0, -1},
  {"\\", "\\\\", 0, -1},
  {"árvíztűrőtükörfúrógép", "árvíztűrőtükörfúrógép", 0, -1},
  {"árvíztűrőtükörfúrógép\n", "árvíztűrőtükörfúrógép\\n", 0, -1},
  {"\x41", "A", 0, -1},
  {"\x7", "\\x07", 0, -1},
  {"\xad", "\\\\xad", 0, -1},
  {"Á\xadÉ", "Á\\\\xadÉ", 0, -1},
  {"\"text\"", "\\\"text\\\"", AUTF8_UNSAFE_QUOTE, -1},
  {"\"te't\"", "\\\"te\\'t\\\"", AUTF8_UNSAFE_QUOTE|AUTF8_UNSAFE_APOSTROPHE, -1},
};

StaticParameterizedTest(StringValueList *string_value_list, test_escaped_text_params, test_utf8utils, test_escaped_text)
{
  gchar *escaped_str = convert_unsafe_utf8_to_escaped_text(string_value_list->str, string_value_list->str_len,
                                                           string_value_list->unsafe_flags);

  cr_assert(eq(str, escaped_str, string_value_list->expected_escaped_str), "Escaped UTF-8 string is not as expected");

  gboolean escaping_was_applied = strcmp(escaped_str, string_value_list->str) != 0;
  cr_assert(eq(int, unsafe_utf8_is_escaping_needed(string_value_list->str, string_value_list->str_len,
                                                   string_value_list->unsafe_flags), escaping_was_applied));
  g_free(escaped_str);
}

typedef struct _SpecialByte
{
  const gchar *raw;
  const gchar *escaped;
  guint32 unsafe_flags;
} SpecialByte;

/* the 8 byte scan must not skip a special byte at any position within or between words */
Test(test_utf8utils, test_escaped_at_every_position)
{
  const SpecialByte special_bytes[] =
  {
    {"\n", "\\n", 0},
    {"\x01", "\\x01", 0},
    {"\x1f", "\\x1f", 0},
    {"\\", "\\\\", 0},
    {"\"", "\\\"", AUTF8_UNSAFE_QUOTE},
    {"\"", "\"", 0},
    {"'", "\\'", AUTF8_UNSAFE_APOSTROPHE},
    {"'", "'", AUTF8_UNSAFE_QUOTE},
    {"\x7f", "\x7f", 0},
    {"\xad", "\\xad", 0},
    {"á", "á", 0},
    {"\xe2\x82\xac", "\xe2\x82\xac", 0},
  };
  const gchar filler[] = "abcdefghijklmnopqrstuvwxyz0123456789 ~!#";

  for (gsize i = 0; i < G_N_ELEMENTS(special_bytes); i++)
    {
      const SpecialByte *special = &special_bytes[i];

      for (gsize pos = 0; pos <= sizeof(filler) - 1; pos++)
        {
          GString *raw = g_string_new_len(filler, pos);
          g_string_append(raw, special->raw);
          g_string_append(raw, filler + pos);

          GString *expected = g_string_new_len(filler, pos);
          g_string_append(expected, special->escaped);
          g_string_append(expected, filler + pos);

          GString *escaped = g_string_new(NULL);
          append_unsafe_utf8_as_escaped_binary(escaped, raw->str, raw->len, special->unsafe_flags);
          cr_assert(eq(str, escaped->str, expected->str), "special byte #%" G_GSIZE_FORMAT " at position %"
                    G_GSIZE_FORMAT, i, pos);

          g_string_free(escaped, TRUE);
          g_string_free(expected, TRUE);
          g_string_free(raw, TRUE);
        }
    }
}

Test(test_utf8utils, test_escaped_embedded_nul)
{
  const gchar raw[] = "0123456789\0abcdef";
  GString *escaped = g_string_new(NULL);

  append_unsafe_utf8_as_escaped_binary(escaped, raw, sizeof(raw) - 1, 0);
  cr_assert(eq(str, escaped->str, "0123456789\\x00abcdef"));
  g_string_free(escaped, TRUE);
}

/*
 * Copyright (c) 2002-2015 Balabit
 * Copyright (c) 1998-2015 Balázs Scheidler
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
#include "csv-scanner.h"
#include "str-utils.h"
#include "string-list.h"
#include "scratch-buffers.h"
#include "messages.h"
#include "compat/string.h"
#include "swar.h"

/************************************************************************
 * CSVScannerOptions
 ************************************************************************/

void
csv_scanner_options_set_flags(CSVScannerOptions *options, guint32 flags)
{
  options->flags = flags;
}

void
csv_scanner_options_set_dialect(CSVScannerOptions *options, CSVScannerDialect dialect)
{
  options->dialect = dialect;
}

void
csv_scanner_options_set_delimiters(CSVScannerOptions *options, const gchar *delimiters)
{
  g_free(options->delimiters);

  if (!delimiters || strcmp(delimiters, ",") == 0)
    options->delimiters = NULL;
  else
    options->delimiters = g_strdup(delimiters);
}

void
csv_scanner_options_set_string_delimiters(CSVScannerOptions *options, GList *string_delimiters)
{
  string_list_free(options->string_delimiters);
  options->string_delimiters = string_delimiters;
}

void
csv_scanner_options_set_quotes_start_and_end(CSVScannerOptions *options, const gchar *quotes_start,
                                             const gchar *quotes_end)
{
  g_free(options->quotes_start);
  g_free(options->quotes_end);
  options->quotes_start = g_strdup(quotes_start);
  options->quotes_end = g_strdup(quotes_end);
}

void
csv_scanner_options_set_quotes(CSVScannerOptions *options, const gchar *quotes)
{
  csv_scanner_options_set_quotes_start_and_end(options, quotes, quotes);
}

void
csv_scanner_options_set_quote_pairs(CSVScannerOptions *options, const gchar *quote_pairs)
{
  gint i;

  g_free(options->quotes_start);
  g_free(options->quotes_end);

  /* this is the fast-path, NULL values will trigger the hard-coded implementation */
  if (!quote_pairs || strcmp(quote_pairs, "\"\"''") == 0)
    {
      options->quotes_start = NULL;
      options->quotes_end = NULL;
      return;
    }

  options->quotes_start = g_malloc((strlen(quote_pairs) / 2) + 1);
  options->quotes_end = g_malloc((strlen(quote_pairs) / 2) + 1);

  for (i = 0; quote_pairs[i] && quote_pairs[i+1]; i += 2)
    {
      options->quotes_start[i / 2] = quote_pairs[i];
      options->quotes_end[i / 2] = quote_pairs[i + 1];
    }
  options->quotes_start[i / 2] = 0;
  options->quotes_end[i / 2] = 0;
}


void
csv_scanner_options_set_null_value(CSVScannerOptions *options, const gchar *null_value)
{
  g_free(options->null_value);
  options->null_value = null_value && null_value[0] ? g_strdup(null_value) : NULL;
}

void
csv_scanner_options_copy(CSVScannerOptions *dst, CSVScannerOptions *src)
{
  csv_scanner_options_set_delimiters(dst, src->delimiters);
  csv_scanner_options_set_quotes_start_and_end(dst, src->quotes_start, src->quotes_end);
  csv_scanner_options_set_null_value(dst, src->null_value);
  csv_scanner_options_set_string_delimiters(dst, string_list_clone(src->string_delimiters));
  dst->dialect = src->dialect;
  dst->flags = src->flags;
}

void
csv_scanner_options_clean(CSVScannerOptions *options)
{
  g_free(options->quotes_start);
  g_free(options->quotes_end);
  g_free(options->null_value);
  g_free(options->delimiters);
  string_list_free(options->string_delimiters);
}

gboolean
csv_scanner_options_validate(CSVScannerOptions *options, gint expected_columns)
{
  if(expected_columns == 0 && (options->flags & CSV_SCANNER_GREEDY))
    {
      msg_error("The greedy flag of csv-parser can not be used without specifying the columns() option");
      return FALSE;
    }

  return TRUE;
}

/************************************************************************
 * CSVScanner
 ************************************************************************/

#define DEFAULT_DELIM_CHAR ','

static gboolean
_is_whitespace_char(gchar ch)
{
  return (ch == ' ' || ch == '\t');
}

/*
 * The scanning functions below get the current position as a pointer (*src) and the end of the input.  They work
 * on a local copy of the position and store it back once they consumed input.  Keeping the position out of
 * CSVScanner lets the compiler keep it in registers instead of reloading it after every call.
 */

/* the first c in src, or the end of the input */
static inline const gchar *
_find_char(const gchar *src, gsize left, gchar c)
{
  const gchar *found = memchr(src, c, left);

  return found ? found : src + left;
}

static gboolean
_is_delimiter_char(CSVScanner *self, gchar ch)
{
  if (self->options->delimiters)
    return _strchr_optimized_for_single_char_haystack(self->options->delimiters, ch) != NULL;
  return ch == DEFAULT_DELIM_CHAR;
}

/* inline, so that the address of the caller's position does not escape */
static inline void
_skip_whitespace(CSVScanner *self, const gchar **src, const gchar *end)
{
  const gchar *p = *src;

  if (self->current_quote)
    {
      /* quoted value, all whitespace is to be removed, even if the delimiter is considered whitespace */
      while (p < end && _is_whitespace_char(*p))
        p++;
    }
  else
    {
      /* in case the value is unquoted, delimiters are never considered
       * whitespace.  This plays a role in case the delimiter is either a
       * space or a tab.  In those cases, a new delimiter starts the next
       * new value to be extracted.  */
      while (p < end && _is_whitespace_char(*p))
        {
          if (_is_delimiter_char(self, *p))
            break;
          p++;
        }
    }
  *src = p;
}

static void
_parse_opening_quote_character_generic(CSVScanner *self, const gchar **src, const gchar *end)
{
  const gchar *p = *src;
  const gchar *quote = *p != '\0'
                       ? _strchr_optimized_for_single_char_haystack(self->options->quotes_start, *p)
                       : NULL;

  if (quote != NULL)
    {
      /* ok, quote character found */
      self->current_quote = self->options->quotes_end[quote - self->options->quotes_start];
      *src = p + 1;
    }
  else
    {
      /* we didn't start with a quote character, no need for escaping, delimiter terminates */
      self->current_quote = 0;
    }
}

static void
_parse_opening_quote_character(CSVScanner *self, const gchar **src, const gchar *end)
{
  if (self->options->quotes_start)
    {
      _parse_opening_quote_character_generic(self, src, end);
      return;
    }

  const gchar *p = *src;

  if (*p == '"' || *p == '\'')
    {
      /* ok, quote character found */
      self->current_quote = *p;
      *src = p + 1;
    }
  else
    {
      self->current_quote = 0;
    }
}

static void
_parse_left_whitespace(CSVScanner *self, const gchar **src, const gchar *end)
{
  if ((self->options->flags & CSV_SCANNER_STRIP_WHITESPACE) == 0)
    return;

  _skip_whitespace(self, src, end);
}

static gint
_decode_xdigit(gchar xdigit)
{
  if (xdigit >= '0' && xdigit <= '9')
    return xdigit - '0';
  if (xdigit >= 'a' && xdigit <= 'f')
    return xdigit - 'a' + 10;
  if (xdigit >= 'A' && xdigit <= 'F')
    return xdigit - 'A' + 10;
  return -1;
}

static gint
_decode_xbyte(gchar xdigit1, gchar xdigit2)
{
  gint nibble_hi, nibble_lo;

  nibble_hi = _decode_xdigit(xdigit1);
  nibble_lo = _decode_xdigit(xdigit2);
  if (nibble_hi < 0 || nibble_lo < 0)
    return -1;
  return (nibble_hi << 4) + nibble_lo;
}

/*
 * the first backslash or quote character in src, or the end of the input
 *
 * Not inlined: gcc would set up the SWAR constants and registers before the loop over the characters of every
 * value, quoted or not.
 */
static G_GNUC_NO_INLINE const gchar *
_find_backslash_or_quote(const gchar *src, gsize left, gchar quote_char)
{
  const guint64 backslash = swar_broadcast('\\');
  const guint64 quote = swar_broadcast(quote_char);
  const gchar *p = src;

  for (; left >= sizeof(guint64); p += sizeof(guint64), left -= sizeof(guint64))
    {
      guint64 word = swar_load(p);
      guint64 hits = swar_equal_bytes(word, backslash) | swar_equal_bytes(word, quote);

      if (hits)
        return p + swar_first_byte(hits);
    }

  for (; left > 0; p++, left--)
    {
      if (*p == '\\' || *p == quote_char)
        return p;
    }
  return p;
}

static void
_parse_characters_with_quotation(CSVScanner *self, const gchar **src, const gchar *end, gboolean *nonliteral_input)
{
  const gchar *p = *src;
  const gchar *nexthop = _find_backslash_or_quote(p, end - p, self->current_quote);
  gchar ch;

  if (nexthop > p)
    {
      g_string_append_len(self->current_value, p, nexthop - p);
      p = nexthop;
      if (p == end)
        goto exit;
    }

  /* quoted character */
  if (self->options->dialect == CSV_SCANNER_ESCAPE_DOUBLE_CHAR &&
      *p == self->current_quote &&
      end - p >= 2 &&
      p[1] == self->current_quote)
    {
      p++;
      ch = *p;
      *nonliteral_input = TRUE;
    }
  else if (self->options->dialect == CSV_SCANNER_ESCAPE_BACKSLASH &&
           *p == '\\' &&
           end - p >= 2)
    {
      p++;
      ch = *p;
      *nonliteral_input = TRUE;
    }
  else if (self->options->dialect == CSV_SCANNER_ESCAPE_BACKSLASH_WITH_SEQUENCES &&
           *p == '\\' &&
           end - p >= 2)
    {
      p++;
      ch = *p;
      *nonliteral_input = TRUE;
      if (ch != self->current_quote)
        {
          switch (ch)
            {
            case 'a':
              ch = '\a';
              break;
            case 'b':
              ch = '\b';
              break;
            case 'f':
              ch = '\f';
              break;
            case 'n':
              ch = '\n';
              break;
            case 'r':
              ch = '\r';
              break;
            case 't':
              ch = '\t';
              break;
            case 'v':
              ch = '\v';
              break;
            case 'x':
              if (end - p >= 3)
                {
                  gint decoded = _decode_xbyte(p[1], p[2]);
                  if (decoded >= 0)
                    {
                      p += 2;
                      ch = decoded;
                    }
                  else
                    ch = 'x';
                }
              break;
            default:
              break;
            }
        }
    }
  else if (*p == self->current_quote)
    {
      self->current_quote = 0;
      p++;
      goto exit;
    }
  else
    {
      ch = *p;
    }
  g_string_append_c(self->current_value, ch);
  p++;
exit:
  *src = p;
}

/* searches for str in list and returns the first occurrence, otherwise NULL */
static gboolean
_match_string_delimiters_at_current_position(const char *input, gsize input_len, GList *string_delimiters,
                                             int *result_length)
{
  GList *l;

  for (l = string_delimiters; l; l = l->next)
    {
      gint len = strlen(l->data);

      if (len <= input_len && memcmp(input, l->data, len) == 0)
        {
          *result_length = len;
          return TRUE;
        }
    }
  return FALSE;
}

static gboolean
_parse_string_delimiters_at_current_position(CSVScanner *self, const gchar **src, const gchar *end)
{
  gint delim_len;

  if (!self->options->string_delimiters)
    return FALSE;

  if (_match_string_delimiters_at_current_position(*src, end - *src,
                                                   self->options->string_delimiters,
                                                   &delim_len))
    {
      *src += delim_len;
      return TRUE;
    }
  return FALSE;
}

static gboolean
_parse_character_delimiters_at_current_position(CSVScanner *self, const gchar **src, const gchar *end,
                                                gboolean *nonliteral_input)
{
  const gchar *p = *src;
  gboolean quoted = FALSE;

  if (self->options->dialect == CSV_SCANNER_ESCAPE_UNQUOTED_DELIMITER &&
      *p == '\\' &&
      end - p >= 2)
    {
      p++;
      *nonliteral_input = quoted = TRUE;
    }
  if (_is_delimiter_char(self, *p))
    {
      /* an escaped delimiter is not one, but the backslash is consumed */
      if (!quoted)
        p++;
      *src = p;
      return !quoted;
    }
  return FALSE;
}

static gboolean
_parse_delimiter(CSVScanner *self, const gchar **src, const gchar *end, gboolean *nonliteral_input)
{
  if (_parse_string_delimiters_at_current_position(self, src, end))
    return TRUE;

  if (_parse_character_delimiters_at_current_position(self, src, end, nonliteral_input))
    return TRUE;

  return FALSE;
}

static void
_parse_unquoted_literal_characters_generic(CSVScanner *self, const gchar **src, const gchar *end)
{
  g_string_append_c(self->current_value, **src);
  *src += 1;
}

static void
_parse_unquoted_literal_characters(CSVScanner *self, const gchar **src, const gchar *end, gboolean *nonliteral_input)
{
  if (self->options->string_delimiters || self->options->delimiters)
    {
      _parse_unquoted_literal_characters_generic(self, src, end);
      return;
    }

  const gchar *p = *src;
  const gchar *delim = _find_char(p, end - p, DEFAULT_DELIM_CHAR);
  const gchar *backslash = NULL;
  while (delim > p)
    {
      if (self->options->dialect == CSV_SCANNER_ESCAPE_UNQUOTED_DELIMITER)
        {
          if (!backslash)
            backslash = _find_char(p, end - p, '\\');
          /* a backslash at the end of the input is a literal one */
          if (backslash < delim && backslash + 1 < end)
            {
              /* backslash before the delimiter, let's copy the value and the escaped character to self->current_value */

              gboolean escaped_delimiter = (backslash + 1) == delim;

              g_string_append_len(self->current_value, p, backslash - p);
              p = backslash + 1;
              g_string_append_c(self->current_value, *p);
              p++;

              if (escaped_delimiter)
                delim = _find_char(p, end - p, DEFAULT_DELIM_CHAR);
              backslash = NULL;
              *nonliteral_input = TRUE;
              continue;
            }
          else
            {
              /* backslash is outside of the current value */
            }
        }

      /* copy everything up to the delimier */
      g_string_append_len(self->current_value, p, delim - p);
      p = delim;
      break;
    }
  *src = p;
}

static void
_parse_value_with_whitespace_and_delimiter(CSVScanner *self, const gchar **src, const gchar *end)
{
  /* was there any escaping in the source string? */
  gboolean nonliteral_input = FALSE;

  self->current_value_start_ofs = *src - self->input;
  while (*src < end)
    {
      if (self->current_quote)
        {
          /* within quotation marks */
          _parse_characters_with_quotation(self, src, end, &nonliteral_input);
        }
      else
        {
          /* unquoted value */
          if (_parse_delimiter(self, src, end, &nonliteral_input))
            break;
          _parse_unquoted_literal_characters(self, src, end, &nonliteral_input);
        }
    }
  if (nonliteral_input)
    self->current_value_start_ofs = -1;
}

static gint
_get_value_length_without_right_whitespace(CSVScanner *self)
{
  gint len = self->current_value->len;

  /* if the value was quoted, we can get rid off whitespace even if they are
   * part of delimiters.  In any other case we won't have delimiters as
   * whitespace on the right side (as they started the next value) */

  while (len > 0 && _is_whitespace_char(*(self->current_value->str + len - 1)))
    len--;

  return len;
}

static inline void
_translate_rstrip_whitespace(CSVScanner *self)
{
  if (self->options->flags & CSV_SCANNER_STRIP_WHITESPACE)
    g_string_truncate(self->current_value, _get_value_length_without_right_whitespace(self));
}

static gboolean
_is_null_value(CSVScanner *self)
{
  return self->current_value->len == strlen(self->options->null_value) &&
         memcmp(self->current_value->str, self->options->null_value, self->current_value->len) == 0;
}

/* inline, so that a scanner without null-value only tests the option */
static inline void
_translate_null_value(CSVScanner *self)
{
  if (self->options->null_value && _is_null_value(self))
    g_string_truncate(self->current_value, 0);
}

static void
_translate_value(CSVScanner *self)
{
  _translate_rstrip_whitespace(self);
  _translate_null_value(self);
}

static gboolean
_is_last_column(CSVScanner *self)
{
  if (self->expected_columns == 0)
    return FALSE;

  if (self->current_column == self->expected_columns - 1)
    return TRUE;

  return FALSE;
}

static gboolean
_switch_to_next_column(CSVScanner *self)
{
  g_string_truncate(self->current_value, 0);
  self->current_value_start_ofs = -1;

  if (self->expected_columns == 0)
    return TRUE;

  switch (self->state)
    {
    case CSV_STATE_INITIAL:
      self->state = CSV_STATE_COLUMNS;
      self->current_column = 0;
      if (self->expected_columns > 0)
        return TRUE;
      self->state = CSV_STATE_FINISH;
      return FALSE;
    case CSV_STATE_COLUMNS:
    case CSV_STATE_GREEDY_COLUMN:
      self->current_column++;
      if (self->current_column <= self->expected_columns - 1)
        return TRUE;
      self->state = CSV_STATE_FINISH;
      return FALSE;
    case CSV_STATE_PARTIAL_INPUT:
    case CSV_STATE_FINISH:
      return FALSE;
    default:
      break;
    }
  g_assert_not_reached();
}

static void
_take_rest(CSVScanner *self, const gchar **src, const gchar *end)
{
  _parse_left_whitespace(self, src, end);
  self->current_value_start_ofs = *src - self->input;
  g_string_truncate(self->current_value, 0);
  g_string_append_len(self->current_value, *src, end - *src);
  *src = end;
  self->state = CSV_STATE_GREEDY_COLUMN;
}

gboolean
csv_scanner_append_rest(CSVScanner *self)
{
  if (self->state == CSV_STATE_FINISH)
    return FALSE;

  self->current_value_start_ofs = self->current_value_start_pos - self->input;
  g_string_truncate(self->current_value, 0);
  g_string_append_len(self->current_value, self->current_value_start_pos,
                      self->input_end - self->current_value_start_pos);
  self->src = self->input_end;
  self->state = CSV_STATE_GREEDY_COLUMN;
  _translate_value(self);
  return TRUE;
}

gboolean
csv_scanner_scan_next(CSVScanner *self)
{
  if (!_switch_to_next_column(self))
    return FALSE;

  const gchar *src = self->src;
  const gchar *end = self->input_end;

  self->current_value_start_pos = src;

  if (_is_last_column(self) && (self->options->flags & CSV_SCANNER_GREEDY))
    {
      _take_rest(self, &src, end);
    }
  else if (src == end)
    {
      /* no more input data and a real column, not a greedy one */
      self->state = self->expected_columns == 0 ? CSV_STATE_FINISH : CSV_STATE_PARTIAL_INPUT;
      return FALSE;
    }
  else
    {
      _parse_opening_quote_character(self, &src, end);
      _parse_left_whitespace(self, &src, end);
      _parse_value_with_whitespace_and_delimiter(self, &src, end);
    }
  self->src = src;
  _translate_value(self);
  return TRUE;
}

/*
 * input does not need to be NUL terminated, a negative input_len means that
 * it is a NUL terminated string.  A NUL within input_len is part of the
 * value it is in.
 */
void
csv_scanner_init(CSVScanner *scanner, CSVScannerOptions *options, const gchar *input, gssize input_len)
{
  memset(scanner, 0, sizeof(*scanner));
  scanner->state = CSV_STATE_INITIAL;
  if (input_len < 0)
    input_len = strlen(input);

  scanner->input = scanner->src = input;
  scanner->input_end = input + input_len;
  scanner->current_value = scratch_buffers_alloc();
  scanner->current_value_start_pos = NULL;
  scanner->current_column = 0;
  scanner->options = options;
}

void
csv_scanner_set_expected_columns(CSVScanner *scanner, gint expected_columns)
{
  scanner->expected_columns = expected_columns;
}

void
csv_scanner_deinit(CSVScanner *self)
{
}

gchar *
csv_scanner_dup_current_value(CSVScanner *self)
{
  return g_strndup(csv_scanner_get_current_value(self),
                   csv_scanner_get_current_value_len(self));
}

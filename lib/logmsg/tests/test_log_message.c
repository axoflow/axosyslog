/*
 * Copyright (c) 2002-2016 Balabit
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
#include "libtest/msg_parse_lib.h"
#include "libtest/persist_lib.h"

#include "apphook.h"
#include "logpipe.h"
#include "scratch-buffers.h"
#include "rcptid.h"

typedef struct _LogMessageTestParams
{
  LogMessage *message;
  LogMessage *cloned_message;
  NVHandle nv_handle;
  NVHandle sd_handle;
  const gchar *tag_name;
} LogMessageTestParams;

static LogMessage *
_construct_log_message(void)
{
  const gchar *raw_msg = "foo";
  LogMessage *msg;

  msg = log_msg_new_empty();
  log_msg_set_value(msg, LM_V_HOST, raw_msg, -1);
  return msg;
}

static LogMessage *
_construct_merge_base_message(void)
{
  LogMessage *msg;

  msg = log_msg_new_empty();
  log_msg_set_value_by_name(msg, "base", "basevalue", -1);
  log_msg_set_tag_by_name(msg, "basetag");
  return msg;
}

static LogMessage *
_construct_merged_message(const gchar *name, const gchar *value)
{
  LogMessage *msg;

  msg = log_msg_new_empty();
  log_msg_set_value_by_name(msg, name, value, -1);
  log_msg_set_tag_by_name(msg, "mergedtag");
  return msg;
}

static void
assert_log_msg_clear_clears_all_properties(LogMessage **message, NVHandle nv_handle,
                                           NVHandle sd_handle, const gchar *tag_name)
{
  (*message)->flags |= LF_LOCAL + LF_UTF8 + LF_INTERNAL + LF_MARK;
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;

  *message = log_msg_make_writable(message, &path_options);

  LogMessage *msg = *message;
  log_msg_clear(msg);

  cr_assert(zero(str, log_msg_get_value(msg, nv_handle, NULL)),
            "Message still contains value after log_msg_clear");

  cr_assert(zero(str, log_msg_get_value(msg, sd_handle, NULL)),
            "Message still contains sdata value after log_msg_clear");

  cr_assert(zero(ptr, msg->saddr), "Message still contains an saddr after log_msg_clear");
  cr_assert(not(log_msg_is_tag_by_name(msg, tag_name)),
            "Message still contains a valid tag after log_msg_clear");
  cr_assert(zero(u32, msg->flags & LF_LOCAL), "Message still contains the 'local' flag after log_msg_clear");
  cr_assert(zero(u32, msg->flags & LF_UTF8), "Message still contains the 'utf8' flag after log_msg_clear");
  cr_assert(zero(u32, msg->flags & LF_MARK), "Message still contains the 'mark' flag after log_msg_clear");
  cr_assert(zero(u32, msg->flags & LF_INTERNAL), "Message still contains the 'internal' flag after log_msg_clear");
}

static void
assert_sdata_value_with_seqnum_equals(LogMessage *msg, guint32 seq_num, const gchar *expected)
{
  GString *result = g_string_sized_new(0);

  log_msg_append_format_sdata(msg, result, seq_num);
  cr_assert(eq(str, result->str, expected), "SDATA value does not match, '%s' vs '%s'", expected, result->str);
  g_string_free(result, TRUE);
}

static void
assert_sdata_value_equals(LogMessage *msg, const gchar *expected)
{
  assert_sdata_value_with_seqnum_equals(msg, 0, expected);
}

static LogMessageTestParams *
log_message_test_params_new(void)
{
  LogMessageTestParams *params = g_new0(LogMessageTestParams, 1);

  params->tag_name = "tag";
  params->message = _construct_log_message();

  params->nv_handle = log_msg_get_value_handle("foo");
  params->sd_handle = log_msg_get_value_handle(".SDATA.foo.bar");

  log_msg_set_value(params->message, params->nv_handle, "value", -1);
  log_msg_set_value(params->message, params->sd_handle, "value", -1);
  params->message->saddr = g_sockaddr_inet_new("1.2.3.4", 5050);
  log_msg_set_tag_by_name(params->message, params->tag_name);

  return params;
}

void
log_message_test_params_free(LogMessageTestParams *params)
{
  log_msg_unref(params->message);

  if (params->cloned_message)
    log_msg_unref(params->cloned_message);

  g_free(params);
}

LogMessage *
log_message_test_params_clone_message(LogMessageTestParams *params)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  params->cloned_message = log_msg_clone_cow(params->message, &path_options);

  return params->cloned_message;
}


void
setup(void)
{
  app_startup();
}

void
teardown(void)
{
  scratch_buffers_explicit_gc();
  deinit_syslogformat_module();
  app_shutdown();
}

TestSuite(log_message, .init = setup, .fini = teardown);

static void
_sdata_append_escaped_bytewise(GString *result, const gchar *sstr, gsize len)
{
  for (gsize i = 0; i < len; i++)
    {
      if (sstr[i] == '"' || sstr[i] == '\\' || sstr[i] == ']')
        g_string_append_c(result, '\\');
      g_string_append_c(result, sstr[i]);
    }
}

Test(log_message, test_sdata_append_escaped_matches_a_bytewise_escape)
{
  /*
   * besides plain text, the bytes that can fool a word at a time test: c ^ 0x01 and c ^ 0x80
   * ('\\' and ']' differ in their lowest bit, so they test each other)
   */
  static const guchar others[] = { 'a', ' ', 0x00, '"' ^ 0x01, '"' ^ 0x80, '\\' ^ 0x80, ']' ^ 0x80, 0xff };
  static const gchar specials[] = { '"', '\\', ']' };
  gchar buffer[48];
  guint32 seed = 1;
  GString *escaped = g_string_new(NULL);
  GString *expected = g_string_new(NULL);

  for (gint round = 0; round < 500; round++)
    {
      guint density = 4 << (round % 4);

      for (gsize i = 0; i < sizeof(buffer); i++)
        {
          seed = seed * 1103515245 + 12345;
          guint r = seed >> 8;
          buffer[i] = (r % density == 0)
                      ? specials[(r / density) % G_N_ELEMENTS(specials)]
                      : (gchar) others[(r / density) % G_N_ELEMENTS(others)];
        }

      for (gsize start = 0; start < sizeof(guint64); start++)
        {
          for (gsize len = 0; start + len <= sizeof(buffer); len++)
            {
              g_string_assign(escaped, "prefix");
              g_string_assign(expected, "prefix");
              log_msg_sdata_append_escaped(escaped, buffer + start, len);
              _sdata_append_escaped_bytewise(expected, buffer + start, len);

              gboolean same = escaped->len == expected->len && memcmp(escaped->str, expected->str, escaped->len) == 0;
              if (!same)
                cr_assert(same, "round=%d start=%" G_GSIZE_FORMAT " len=%" G_GSIZE_FORMAT, round, start, len);
            }
        }
    }

  g_string_free(expected, TRUE);
  g_string_free(escaped, TRUE);
}

Test(log_message, test_log_message_can_be_created_and_freed)
{
  LogMessage *msg = _construct_log_message();
  log_msg_unref(msg);
}

Test(log_message, test_log_message_can_be_cleared)
{
  LogMessageTestParams *params = log_message_test_params_new();

  log_message_test_params_clone_message(params);

  assert_log_msg_clear_clears_all_properties(&params->message, params->nv_handle,
                                             params->sd_handle, params->tag_name);
  assert_log_msg_clear_clears_all_properties(&params->cloned_message, params->nv_handle,
                                             params->sd_handle, params->tag_name);

  log_message_test_params_free(params);
}

Test(log_message, test_log_message_clear_sdata_unsets_all_sdata)
{
  LogMessageTestParams *params = log_message_test_params_new();

  log_msg_clear_sdata(params->message);

  cr_assert(eq(u8, params->message->num_sdata, 0));
  cr_assert(zero(str, log_msg_get_value(params->message, params->sd_handle, NULL)),
            "Message still contains sdata value after log_msg_clear_sdata");

  log_message_test_params_free(params);
}

Test(log_message, test_log_msg_clear_handles_cloned_noninline_tags_properly)
{
  LogMessage *msg = _construct_log_message();

  for (gint i = 0; i < 100; i++)
    {
      gchar tag_name[32];

      g_snprintf(tag_name, sizeof(tag_name), "tag%d", i);
      log_msg_set_tag_by_name(msg, tag_name);
    }

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  LogMessage *cloned = log_msg_clone_cow(msg, &path_options);

  log_msg_clear(cloned);

  for (gint i = 0; i < 100; i++)
    {
      gchar tag_name[32];

      g_snprintf(tag_name, sizeof(tag_name), "tag%d", i);
      cr_assert(not(log_msg_is_tag_by_name(cloned, tag_name)));
    }
  log_msg_unref(cloned);
  log_msg_unref(msg);

}

Test(log_message, test_rcptid_is_automatically_assigned_to_a_newly_created_log_message)
{
  LogMessage *msg;
  PersistState *state = clean_and_create_persist_state_for_test("test_values.persist");
  rcptid_init(state, TRUE);

  msg = log_msg_new_empty();
  cr_assert(eq(u64, msg->rcptid, 1), "rcptid is not automatically set");
  log_msg_unref(msg);

  commit_and_destroy_persist_state(state);
  rcptid_deinit();
}

Test(log_message, test_log_message_merge_with_empty_context)
{
  LogMessageTestParams *params = log_message_test_params_new();
  LogMessage *context[] = {};

  log_message_test_params_clone_message(params);

  log_msg_merge_context(params->message, context, 0);
  assert_log_messages_equal(params->message, params->cloned_message);

  log_message_test_params_free(params);
}

Test(log_message, test_log_message_merge_unset_value)
{
  LogMessage *msg;
  GPtrArray *context = g_ptr_array_sized_new(0);

  msg = _construct_merge_base_message();
  g_ptr_array_add(context, _construct_merged_message("merged", "mergedvalue"));
  log_msg_merge_context(msg, (LogMessage **) context->pdata, context->len);

  assert_log_message_value_by_name(msg, "base", "basevalue");
  assert_log_message_value_by_name(msg, "merged", "mergedvalue");
  g_ptr_array_foreach(context, (GFunc) log_msg_unref, NULL);
  g_ptr_array_free(context, TRUE);
  log_msg_unref(msg);
}

Test(log_message, test_log_message_merge_doesnt_overwrite_already_set_values)
{
  LogMessage *msg;
  GPtrArray *context = g_ptr_array_sized_new(0);

  msg = _construct_merge_base_message();
  g_ptr_array_add(context, _construct_merged_message("base", "mergedvalue"));
  log_msg_merge_context(msg, (LogMessage **) context->pdata, context->len);

  assert_log_message_value_by_name(msg, "base", "basevalue");
  g_ptr_array_foreach(context, (GFunc) log_msg_unref, NULL);
  g_ptr_array_free(context, TRUE);
  log_msg_unref(msg);
}

Test(log_message, test_log_message_merge_merges_the_closest_value_in_the_context)
{
  LogMessage *msg;
  GPtrArray *context = g_ptr_array_sized_new(0);

  msg = _construct_merge_base_message();
  g_ptr_array_add(context, _construct_merged_message("merged", "mergedvalue1"));
  g_ptr_array_add(context, _construct_merged_message("merged", "mergedvalue2"));
  log_msg_merge_context(msg, (LogMessage **) context->pdata, context->len);

  assert_log_message_value_by_name(msg, "merged", "mergedvalue2");
  g_ptr_array_foreach(context, (GFunc) log_msg_unref, NULL);
  g_ptr_array_free(context, TRUE);
  log_msg_unref(msg);
}

Test(log_message, test_log_message_merge_merges_from_all_messages_in_the_context)
{
  LogMessage *msg;
  GPtrArray *context = g_ptr_array_sized_new(0);

  msg = _construct_merge_base_message();
  g_ptr_array_add(context, _construct_merged_message("merged1", "mergedvalue1"));
  g_ptr_array_add(context, _construct_merged_message("merged2", "mergedvalue2"));
  g_ptr_array_add(context, _construct_merged_message("merged3", "mergedvalue3"));
  log_msg_merge_context(msg, (LogMessage **) context->pdata, context->len);

  assert_log_message_value_by_name(msg, "merged1", "mergedvalue1");
  assert_log_message_value_by_name(msg, "merged2", "mergedvalue2");
  assert_log_message_value_by_name(msg, "merged3", "mergedvalue3");
  g_ptr_array_foreach(context, (GFunc) log_msg_unref, NULL);
  g_ptr_array_free(context, TRUE);
  log_msg_unref(msg);
}

Test(log_message, test_log_message_merge_leaves_base_tags_intact)
{
  LogMessage *msg;
  GPtrArray *context = g_ptr_array_sized_new(0);

  msg = _construct_merge_base_message();
  g_ptr_array_add(context, _construct_merged_message("merged1", "mergedvalue1"));
  log_msg_merge_context(msg, (LogMessage **) context->pdata, context->len);

  assert_log_message_has_tag(msg, "basetag");
  assert_log_message_doesnt_have_tag(msg, "mergedtag");
  g_ptr_array_foreach(context, (GFunc) log_msg_unref, NULL);
  g_ptr_array_free(context, TRUE);
  log_msg_unref(msg);
}

Test(log_message, test_log_msg_set_value_indirect_with_self_referencing_handle_results_in_a_nonindirect_value)
{
  LogMessageTestParams *params = log_message_test_params_new();
  gssize value_len;

  log_msg_set_value_indirect(params->message, params->nv_handle, params->nv_handle, 0, 5);
  cr_assert(eq(str, log_msg_get_value(params->message, params->nv_handle, &value_len), "value"),
            "indirect self-reference value doesn't match");

  log_message_test_params_free(params);
}

Test(log_message, test_log_msg_get_value_with_time_related_macro)
{
  LogMessage *msg;
  gssize value_len;
  NVHandle handle;
  const char *date_value;

  msg = log_msg_new_empty();
  msg->timestamps[LM_TS_STAMP].ut_sec = 1389783444;
  msg->timestamps[LM_TS_STAMP].ut_gmtoff = 3600;

  handle = log_msg_get_value_handle("ISODATE");
  date_value = log_msg_get_value(msg, handle, &value_len);
  cr_assert(eq(str, date_value, "2014-01-15T11:57:24+01:00"),
            "ISODATE macro value does not match! value=%s", date_value);

  log_msg_unref(msg);
}

Test(log_message, test_local_logmsg_created_with_the_right_flags_and_timestamps)
{
  LogMessage *msg = log_msg_new_local();

  gboolean are_equals = unix_time_eq(&msg->timestamps[LM_TS_STAMP], &msg->timestamps[LM_TS_RECVD]);

  cr_assert(ne(u32, (msg->flags & LF_LOCAL), 0),
            "LogMessage created by log_msg_new_local() should have LF_LOCAL flag set");
  cr_assert(are_equals, "The timestamps in a LogMessage created by log_msg_new_local() should be equals");

  log_msg_unref(msg);
}

Test(log_message, test_sdata_sanitization)
{
  LogMessage *msg;
  /* These keys looks strange, but JSON object can be parsed to SDATA,
   * so the key could contain any character, while the specification
   * does not declare any way to encode the keys, just the values.
   * The goal is to have a syntactically valid syslog message.
   *
   * Block names are sanitized with the same function as the keys,
   * thus no need for exhaust testing, added just one case to the end
   * to see if business logic applied. */

  msg = log_msg_new_empty();
  log_msg_set_value_by_name(msg, ".SDATA.foo.bar[0]", "value[0]", -1);
  assert_sdata_value_equals(msg, "[foo bar%5B0%5D=\"value[0\\]\"]");
  log_msg_unref(msg);

  msg = log_msg_new_empty();
  log_msg_set_value_by_name(msg, ".SDATA.foo.bácsi", "bácsi", -1);
  assert_sdata_value_equals(msg, "[foo b%C3%A1csi=\"bácsi\"]");
  log_msg_unref(msg);

  msg = log_msg_new_empty();
  log_msg_set_value_by_name(msg, ".SDATA.foo.sp ace", "sp ace", -1);
  assert_sdata_value_equals(msg, "[foo sp%20ace=\"sp ace\"]");
  log_msg_unref(msg);

  msg = log_msg_new_empty();
  log_msg_set_value_by_name(msg, ".SDATA.foo.eq=al", "eq=al", -1);
  assert_sdata_value_equals(msg, "[foo eq%3Dal=\"eq=al\"]");
  log_msg_unref(msg);

  msg = log_msg_new_empty();
  log_msg_set_value_by_name(msg, ".SDATA.foo.quo\"te", "quo\"te", -1);
  assert_sdata_value_equals(msg, "[foo quo%22te=\"quo\\\"te\"]");
  log_msg_unref(msg);

  msg = log_msg_new_empty();
  log_msg_set_value_by_name(msg, ".SDATA.fo@o[0].bar", "value", -1);
  assert_sdata_value_equals(msg, "[fo@o%5B0%5D bar=\"value\"]");
  log_msg_unref(msg);
}

Test(log_message, test_sdata_value_is_updated_by_sdata_name_value_pairs)
{
  LogMessage *msg;

  msg = log_msg_new_empty();
  log_msg_set_value_by_name(msg, ".SDATA.foo.bar1", "value", -1);
  assert_sdata_value_equals(msg, "[foo bar1=\"value\"]");
  log_msg_set_value_by_name(msg, ".SDATA.foo.bar2", "value", -1);
  assert_sdata_value_equals(msg, "[foo bar1=\"value\" bar2=\"value\"]");
  log_msg_set_value_by_name(msg, ".SDATA.foo.bar3", "value", -1);
  assert_sdata_value_equals(msg, "[foo bar1=\"value\" bar2=\"value\" bar3=\"value\"]");
  log_msg_set_value_by_name(msg, ".SDATA.post.value1", "value", -1);
  assert_sdata_value_equals(msg, "[post value1=\"value\"][foo bar1=\"value\" bar2=\"value\" bar3=\"value\"]");
  log_msg_set_value_by_name(msg, ".SDATA.post.value2", "value", -1);
  assert_sdata_value_equals(msg,
                            "[post value1=\"value\" value2=\"value\"][foo bar1=\"value\" bar2=\"value\" bar3=\"value\"]");
  log_msg_unref(msg);
}

Test(log_message, test_sdata_seqnum_adds_meta_sequence_id)
{
  LogMessage *msg;

  msg = log_msg_new_empty();
  log_msg_set_value_by_name(msg, ".SDATA.foo.bar1", "value", -1);
  log_msg_set_value_by_name(msg, ".SDATA.foo.bar2", "value", -1);
  log_msg_set_value_by_name(msg, ".SDATA.foo.bar3", "value", -1);
  assert_sdata_value_with_seqnum_equals(msg, 5,
                                        "[foo bar1=\"value\" bar2=\"value\" bar3=\"value\"][meta sequenceId=\"5\"]");
  log_msg_set_value_by_name(msg, ".SDATA.meta.foobar", "value", -1);
  assert_sdata_value_with_seqnum_equals(msg, 6,
                                        "[meta sequenceId=\"6\" foobar=\"value\"][foo bar1=\"value\" bar2=\"value\" bar3=\"value\"]");
  log_msg_unref(msg);
}

Test(log_message, test_sdata_value_omits_unset_values)
{
  LogMessage *msg;

  msg = log_msg_new_empty();
  log_msg_set_value_by_name(msg, ".SDATA.foo.bar1", "value", -1);
  log_msg_set_value_by_name(msg, ".SDATA.foo.bar2", "value", -1);
  log_msg_set_value_by_name(msg, ".SDATA.foo.bar3", "value", -1);
  assert_sdata_value_equals(msg, "[foo bar1=\"value\" bar2=\"value\" bar3=\"value\"]");
  log_msg_unset_value_by_name(msg, ".SDATA.foo.bar2");
  assert_sdata_value_equals(msg, "[foo bar1=\"value\" bar3=\"value\"]");
  log_msg_unset_value_by_name(msg, ".SDATA.foo.bar1");
  log_msg_unset_value_by_name(msg, ".SDATA.foo.bar3");
  assert_sdata_value_equals(msg, "");
  log_msg_unref(msg);
}

Test(log_message, test_value_retains_type_information)
{
  LogMessage *msg;
  LogMessageValueType type;
  const gchar *value;

  msg = log_msg_new_empty();

  /* unset */
  value = log_msg_get_value_by_name_with_type(msg, "nvpair", NULL, &type);
  cr_assert(zero(str, value));
  cr_assert(eq(u8, type, LM_VT_NULL));

  /* set with a specific type */
  log_msg_set_value_by_name_with_type(msg, "nvpair", "value", -1, LM_VT_JSON);
  value = log_msg_get_value_by_name_with_type(msg, "nvpair", NULL, &type);
  cr_assert(eq(str, value, "value"));
  cr_assert(eq(u8, type, LM_VT_JSON));

  /* changed with a specific type */
  log_msg_set_value_by_name_with_type(msg, "nvpair", "123", -1, LM_VT_INTEGER);
  value = log_msg_get_value_by_name_with_type(msg, "nvpair", NULL, &type);
  cr_assert(eq(str, value, "123"));
  cr_assert(eq(u8, type, LM_VT_INTEGER));

  /* unset becomes string again */
  log_msg_unset_value_by_name(msg, "nvpair");
  value = log_msg_get_value_by_name_with_type(msg, "nvpair", NULL, &type);
  cr_assert(zero(str, value), "value");
  cr_assert(eq(u8, type, LM_VT_NULL));

  log_msg_unref(msg);
}

Test(log_message, test_macro_is_always_a_string)
{
  LogMessage *msg;
  LogMessageValueType type;
  const gchar *value;

  msg = log_msg_new_empty();
  value = log_msg_get_value_by_name_with_type(msg, "FACILITY", NULL, &type);
  cr_assert(eq(str, value, "user"));
  cr_assert(eq(u8, type, LM_VT_STRING));

  log_msg_unref(msg);
}

Test(log_message, test_macro_value_is_set_and_is_a_string)
{
  LogMessage *msg;
  LogMessageValueType type;
  const gchar *value;

  msg = log_msg_new_empty();
  value = log_msg_get_value_if_set_with_type(msg, log_msg_get_value_handle("FACILITY"), NULL, &type);
  cr_assert(eq(str, value, "user"));
  cr_assert(eq(u8, type, LM_VT_STRING));

  log_msg_unref(msg);
}

Test(log_message, test_set_match_returns_the_same_value_in_get)
{
  LogMessage *msg;

  msg = log_msg_new_empty();
  log_msg_set_match(msg, 0, "match0", -1);
  assert_log_message_match_value(msg, 0, "match0");
  log_msg_unref(msg);
}

Test(log_message, test_unset_match_returns_null)
{
  LogMessage *msg;

  msg = log_msg_new_empty();

  /* initially, it is unset */
  const gchar *value = log_msg_get_match_if_set_with_type(msg, 0, NULL, NULL);
  cr_assert(zero(ptr, value));

  /* after setting it, it is set */
  log_msg_set_match(msg, 0, "match0", -1);
  value = log_msg_get_match_if_set_with_type(msg, 0, NULL, NULL);
  cr_assert(eq(str, value, "match0"));

  /* after unset()-ing, it is unset */
  log_msg_unset_match(msg, 0);
  value = log_msg_get_match_if_set_with_type(msg, 0, NULL, NULL);
  cr_assert(zero(ptr, value));

  log_msg_unref(msg);
}

Test(log_message, test_match_alias_numbered_macros)
{
  LogMessage *msg;

  msg = log_msg_new_empty();

  /* set $0 */
  log_msg_set_match(msg, 0, "match0", -1);

  /* check both get_value and get_match returns the same */
  assert_log_message_match_value(msg, 0, "match0");
  assert_log_message_value_by_name(msg, "0", "match0");

  /* set using set_match() */
  log_msg_set_match(msg, 0, "match0-update1", -1);
  assert_log_message_match_value(msg, 0, "match0-update1");
  assert_log_message_value_by_name(msg, "0", "match0-update1");

  /* set using set_value() */
  log_msg_set_value_by_name(msg, "0", "match0-update2", -1);
  assert_log_message_match_value(msg, 0, "match0-update2");
  assert_log_message_value_by_name(msg, "0", "match0-update2");

  /* unset using unset_match() */
  log_msg_unset_match(msg, 0);
  assert_log_message_value_unset_by_name(msg, "0");

  /* unset using unset_value() */
  log_msg_set_value_by_name(msg, "0", "match0-update3", -1);
  assert_log_message_match_value(msg, 0, "match0-update3");
  log_msg_unset_value_by_name(msg, "0");
  assert_log_message_value_unset_by_name(msg, "0");

  log_msg_set_match(msg, 128, "match128", -1);
  assert_log_message_value_by_name(msg, "128", "match128");
  log_msg_unref(msg);
}

Test(log_message, test_set_match_access_out_of_range_are_ignored)
{
  LogMessage *msg;

  msg = log_msg_new_empty();
  log_msg_set_value(msg, LM_V_MESSAGE, "dummy-value", -1);

  /* set $0 */
  log_msg_set_match(msg, 0, "match0", -1);
  log_msg_set_match(msg, 1, "match1", -1);
  log_msg_set_match(msg, 255, "match255", -1);
  assert_log_message_match_value(msg, 0, "match0");
  assert_log_message_match_value(msg, 1, "match1");
  assert_log_message_match_value(msg, 255, "match255");

  log_msg_set_match(msg, 256, "match256", -1);
  assert_log_message_match_value(msg, 256, "");

  log_msg_set_match_indirect(msg, 256, LM_V_MESSAGE, 0, 1);
  assert_log_message_match_value(msg, 256, "");

  log_msg_set_value_indirect(msg, log_msg_get_value_handle("256"), LM_V_MESSAGE, 0, 5);
  assert_log_message_value_by_name(msg, "256", "dummy");

  log_msg_unref(msg);
}

Test(log_message,
     test_value_that_looks_like_out_of_range_match_behaves_like_a_regular_nv_pair_and_cannot_be_accessed_as_a_match)
{
  LogMessage *msg;

  msg = log_msg_new_empty();
  log_msg_set_value(msg, LM_V_MESSAGE, "dummy-value", -1);

  log_msg_set_value_indirect(msg, log_msg_get_value_handle("256"), LM_V_MESSAGE, 0, 5);
  assert_log_message_value_by_name(msg, "256", "dummy");
  assert_log_message_match_value(msg, 256, "");

  log_msg_unref(msg);
}

Test(log_message, test_log_message_updates_num_matches_according_to_matches_being_set)
{
  LogMessage *msg;

  msg = log_msg_new_empty();
  cr_assert(eq(u8, msg->num_matches, 0));
  log_msg_set_match(msg, 1, "match1", -1);
  cr_assert(eq(u8, msg->num_matches, 2));
  log_msg_set_match(msg, 2, "match2", -1);
  cr_assert(eq(u8, msg->num_matches, 3));
  log_msg_set_match(msg, 3, "match3", -1);
  cr_assert(eq(u8, msg->num_matches, 4));

  log_msg_unref(msg);
}

Test(log_message, test_format_matches_produces_a_list_of_matches_even_if_populated_via_explicit_set)
{
  LogMessage *msg;
  GString *result = g_string_new("");

  msg = log_msg_new_empty();
  log_msg_set_match(msg, 1, "match1", -1);
  log_msg_set_match(msg, 2, "match2", -1);
  log_msg_set_match(msg, 3, "match3", -1);

  log_msg_format_matches(msg, result);
  cr_assert(eq(str, result->str, "match1,match2,match3"));

  log_msg_set_match(msg, 4, "match4", -1);
  g_string_truncate(result, 0);
  log_msg_format_matches(msg, result);
  cr_assert(eq(str, result->str, "match1,match2,match3,match4"));

  g_string_free(result, TRUE);
  log_msg_unref(msg);
}

Test(log_message, test_format_matches_resets_match_values_if_an_out_of_range_element_is_set)
{
  LogMessage *msg;
  GString *result = g_string_new("");

  msg = log_msg_new_empty();
  log_msg_set_match(msg, 1, "match1", -1);
  log_msg_set_match(msg, 2, "match2", -1);
  log_msg_set_match(msg, 3, "match3", -1);
  log_msg_set_match(msg, 4, "match4", -1);
  log_msg_truncate_matches(msg, 4);

  log_msg_format_matches(msg, result);
  /* $4 missing due to num_matches changed */
  cr_assert(eq(str, result->str, "match1,match2,match3"));

  /* $4 was set but was not part of the array, setting $7  */
  log_msg_set_match(msg, 7, "match7", -1);

  g_string_truncate(result, 0);
  log_msg_format_matches(msg, result);
  /* match 4 is unset even though it did hold a value before, the other in-between elements are similarly empty */
  cr_assert(eq(str, result->str, "match1,match2,match3,\"\",\"\",\"\",match7"));

  /* fill the whole */
  log_msg_set_match(msg, 4, "updated-match4", -1);
  g_string_truncate(result, 0);
  log_msg_format_matches(msg, result);
  /* match 5 still missing as the "whole" was just filled, but that does not include match 5 */
  cr_assert(eq(str, result->str, "match1,match2,match3,updated-match4,\"\",\"\",match7"));

  g_string_free(result, TRUE);
  log_msg_unref(msg);
}

Test(log_message, test_changing_num_matches_causes_numbered_matches_to_become_undefined)
{
  LogMessage *msg;
  GString *result = g_string_new("");

  msg = log_msg_new_empty();
  log_msg_set_match(msg, 1, "match1", -1);
  log_msg_set_match(msg, 2, "match2", -1);
  log_msg_set_match(msg, 3, "match3", -1);

  cr_assert(eq(u8, msg->num_matches, 4));
  assert_log_message_match_value(msg, 3, "match3");
  log_msg_truncate_matches(msg, 3);
  assert_log_message_match_value(msg, 3, "");

  log_msg_format_matches(msg, result);
  cr_assert(eq(str, result->str, "match1,match2"));

  g_string_free(result, TRUE);
  log_msg_unref(msg);
}

Test(log_message, test_clear_matches_call_resets_all_matches_to_unset)
{
  LogMessage *msg;

  msg = log_msg_new_empty();
  log_msg_set_match(msg, 0, "match0", -1);
  log_msg_set_match(msg, 1, "match1", -1);
  log_msg_set_match(msg, 2, "match2", -1);
  log_msg_set_match(msg, 3, "match3", -1);

  cr_assert(eq(u8, msg->num_matches, 4));
  log_msg_clear_matches(msg);
  cr_assert(eq(u8, msg->num_matches, 0));

  assert_log_message_match_value(msg, 0, "");
  assert_log_message_match_value(msg, 1, "");
  assert_log_message_match_value(msg, 2, "");
  assert_log_message_match_value(msg, 3, "");

  log_msg_unref(msg);
}

Test(log_message, when_get_indirect_value_with_null_value_len_abort_instead_of_sigsegv, .signal=SIGABRT)
{
  LogMessageTestParams *params = log_message_test_params_new();

  NVHandle indirect = log_msg_get_value_handle("INDIRECT");
  log_msg_set_value_indirect(params->message, indirect, params->nv_handle, 0, 5);
  log_msg_get_value(params->message, indirect, NULL);

  log_message_test_params_free(params);
}

Test(log_message, test_cow_writing_cloned_message)
{
  LogMessage *msg = _construct_log_message();
  log_msg_set_value_by_name(msg, "orig_name", "orig_value", -1);

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  LogMessage *cloned = log_msg_clone_cow(msg, &path_options);

  log_msg_set_value_by_name(cloned, "cloned_name", "cloned_value", -1);
  log_msg_set_value_by_name(cloned, "orig_name", "modified_value", -1);

  cr_assert(eq(str, log_msg_get_value_by_name(msg, "orig_name", NULL), "orig_value"),
            "Modifications on a COW-cloned message should not leak into the original message; actual: %s, expected: %s",
            log_msg_get_value_by_name(msg, "orig_name", NULL), "orig_value");

  NVHandle cloned_name = log_msg_get_value_handle("cloned_name");
  gssize value_length;
  cr_assert(zero(ptr, log_msg_get_value_if_set(msg, cloned_name, &value_length)),
            "Modifications on a COW-cloned message should not leak into the original message");

  log_msg_unref(cloned);
  log_msg_unref(msg);
}


Test(log_message, test_cow_clone_payload_grows_beyond_the_clone_allocation)
{
  LogMessage *msg = _construct_log_message();
  log_msg_set_value_by_name(msg, "orig_name", "orig_value", -1);

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  LogMessage *cloned = log_msg_clone_cow(msg, &path_options);

  /* the clone starts out with a copy of the payload in its own allocation */
  cr_assert(ne(ptr, cloned->payload, msg->payload));
  cr_assert(cloned->payload->borrowed);
  cr_assert(eq(str, log_msg_get_value_by_name(cloned, "orig_name", NULL), "orig_value"));

  gchar *long_value = g_strnfill(4096, 'x');
  log_msg_set_value_by_name(cloned, "long_name", long_value, -1);
  cr_assert_not(cloned->payload->borrowed);

  cr_assert(eq(str, log_msg_get_value_by_name(cloned, "long_name", NULL), long_value));
  cr_assert(eq(str, log_msg_get_value_by_name(cloned, "orig_name", NULL), "orig_value"));
  cr_assert(eq(str, log_msg_get_value_by_name(msg, "orig_name", NULL), "orig_value"));

  NVHandle long_name = log_msg_get_value_handle("long_name");
  gssize value_length;
  cr_assert(zero(ptr, log_msg_get_value_if_set(msg, long_name, &value_length)));

  g_free(long_value);
  log_msg_unref(cloned);
  log_msg_unref(msg);
}

Test(log_message, test_cow_make_writable)
{
  LogMessage *msg = _construct_log_message();
  log_msg_set_value_by_name(msg, "orig_name", "orig_value", -1);

  log_msg_write_protect(msg);
  cr_assert(log_msg_is_write_protected(msg));

  LogMessage *orig_msg = log_msg_ref(msg);

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  log_msg_make_writable(&msg, &path_options);

  log_msg_set_value_by_name(msg, "orig_name2", "orig_value2", -1);

  NVHandle orig_name2 = log_msg_get_value_handle("orig_name2");
  gssize value_length;
  cr_assert(zero(ptr, log_msg_get_value_if_set(orig_msg, orig_name2, &value_length)),
            "Modifications on a COW-cloned message should not leak into the original message");

  log_msg_unref(orig_msg);
  log_msg_unref(msg);
}

Test(log_message, test_cow_unset_value)
{
  LogMessage *msg = _construct_log_message();
  log_msg_set_value_by_name(msg, "orig_name", "orig_value", -1);
  log_msg_write_protect(msg);

  LogMessage *orig_msg = log_msg_ref(msg);

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  log_msg_make_writable(&msg, &path_options);

  log_msg_unset_value_by_name(msg, "orig_name");

  cr_assert(eq(str, log_msg_get_value_by_name(orig_msg, "orig_name", NULL), "orig_value"),
            "Unsetting a value in a COW-cloned message should not unset the value in the original message; actual: %s, expected: %s",
            log_msg_get_value_by_name(orig_msg, "orig_name", NULL), "orig_value");

  log_msg_unref(orig_msg);
  log_msg_unref(msg);
}

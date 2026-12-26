/*
 * Copyright (c) 2022 One Identity
 * Copyright (c) 2022 László Várady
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

#include "apphook.h"
#include "cfg.h"
#include "syslog-format.h"
#include "logmsg/logmsg.h"
#include "msg-format.h"
#include "scratch-buffers.h"

#include <string.h>

GlobalConfig *cfg;
MsgFormatOptions parse_options;

static void
setup(void)
{
  app_startup();
  syslog_format_init();

  cfg = cfg_new_snippet();
  msg_format_options_defaults(&parse_options);
  msg_format_options_init(&parse_options, cfg);
}

static void
teardown(void)
{
  msg_format_options_destroy(&parse_options);
  scratch_buffers_explicit_gc();
  app_shutdown();
  cfg_free(cfg);
}

TestSuite(syslog_format, .init = setup, .fini = teardown);

Test(syslog_format, parser_should_not_spin_on_non_zero_terminated_input, .timeout = 10)
{
  const gchar *data = "<182>2022-08-17T05:02:28.217 mymachine su: 'su root' failed for lonvick on /dev/pts/8";
  /* chosen carefully to reproduce a bug */
  gsize data_length = 27;

  LogMessage *msg = log_msg_new_empty();

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));

  log_msg_unref(msg);
}

Test(syslog_format, cisco_sequence_id_non_zero_termination)
{
  const gchar *data = "<189>65536: ";
  gsize data_length = strlen(data);

  LogMessage *msg = log_msg_new_empty();

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));
  cr_assert(eq(str, log_msg_get_value_by_name(msg, ".SDATA.meta.sequenceId", NULL), "65536"));

  log_msg_unref(msg);
}

Test(syslog_format, rfc3164_error_invalid_pri)
{
  /* incorrect pri value */
  const gchar *data = "<189 Feb  3 12:34:56 host program[pid]: message";
  gsize data_length = strlen(data);

  LogMessage *msg = log_msg_new_empty();

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));
  assert_log_message_value_by_name(msg, "MSG", "<189 Feb  3 12:34:56 host program[pid]: message");
  assert_log_message_has_tag(msg, "syslog.invalid_pri");

  log_msg_unref(msg);
}

Test(syslog_format, rfc3164_check_program_valid_name)
{
  const gchar *data =
    "<189> Feb  3 12:34:56 host program_0123456789-abcdefghijklmnopqrstuvwxyz(ABCDEFGHIJKLMNOPQRSTUVWXYZ).valid/chars[pid]: message";
  gsize data_length = strlen(data);

  LogMessage *msg = log_msg_new_empty();

  parse_options.flags |= LP_CHECK_PROGRAM;

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));
  assert_log_message_value_by_name(msg, "HOST", "host");
  assert_log_message_value_by_name(msg, "PROGRAM",
                                   "program_0123456789-abcdefghijklmnopqrstuvwxyz(ABCDEFGHIJKLMNOPQRSTUVWXYZ).valid/chars");
  assert_log_message_value_by_name(msg, "PID", "pid");
  assert_log_message_value_by_name(msg, "MSG", "message");
  assert_log_message_value_by_name(msg, "MSGFORMAT", "syslog:rfc3164");
  cr_assert(not(log_msg_is_tag_by_name(msg, "syslog.rfc3164_invalid_program")));

  log_msg_unref(msg);
}

Test(syslog_format, freebsd_kernel_message_without_timestamp_keeps_payload)
{
  const gchar *data = "<6>em0: link state changed to DOWN";
  gsize data_length = strlen(data);

  LogMessage *msg = log_msg_new_empty();

  parse_options.flags |= LP_LOCAL;

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));
  cr_assert(eq(int, msg->pri, 6));
  assert_log_message_value_by_name(msg, "PROGRAM", "kernel");
  assert_log_message_value_by_name(msg, "MSG", "em0: link state changed to DOWN");

  log_msg_unref(msg);
}

Test(syslog_format, rfc3164_no_parse_program_preserves_kernel_payload)
{
  const gchar *data = "<13>Jun 25 14:41:47 host (ada4:ahcich5:0:0:0): WRITE_FPDMA_QUEUED";
  gsize data_length = strlen(data);

  LogMessage *msg = log_msg_new_empty();

  parse_options.flags |= LP_NO_PARSE_PROGRAM;

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));
  cr_assert(eq(int, msg->pri, 13));
  assert_log_message_value_by_name(msg, "HOST", "host");
  assert_log_message_value_by_name(msg, "PROGRAM", "");
  assert_log_message_value_by_name(msg, "MSG", "(ada4:ahcich5:0:0:0): WRITE_FPDMA_QUEUED");

  log_msg_unref(msg);
}

Test(syslog_format, no_parse_program_flag_is_registered)
{
  cr_assert(msg_format_options_process_flag(&parse_options, "no-parse-program"));
  cr_assert(not(zero(int, parse_options.flags & LP_NO_PARSE_PROGRAM)));
}

Test(syslog_format, rfc3164_check_program_decimal_number)
{
  const gchar *data = "<189> Feb  3 12:34:56 host 323235243.2354[pid]: message";
  gsize data_length = strlen(data);

  LogMessage *msg = log_msg_new_empty();

  parse_options.flags |= LP_CHECK_PROGRAM;

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));
  assert_log_message_value_by_name(msg, "HOST", "host");
  assert_log_message_value_by_name(msg, "PROGRAM", "");
  assert_log_message_value_by_name(msg, "PID", "");
  assert_log_message_value_by_name(msg, "MSG", "323235243.2354[pid]: message");
  assert_log_message_value_by_name(msg, "MSGFORMAT", "syslog:rfc3164");
  assert_log_message_has_tag(msg, "syslog.rfc3164_invalid_program");

  log_msg_unref(msg);
}

Test(syslog_format, rfc3164_check_program_invalid_character)
{
  const gchar *data = "<189> Feb  3 12:34:56 host program![pid]: message";
  gsize data_length = strlen(data);

  LogMessage *msg = log_msg_new_empty();

  parse_options.flags |= LP_CHECK_PROGRAM;

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));
  assert_log_message_value_by_name(msg, "HOST", "host");
  assert_log_message_value_by_name(msg, "PROGRAM", "");
  assert_log_message_value_by_name(msg, "PID", "");
  assert_log_message_value_by_name(msg, "MSG", "program![pid]: message");
  assert_log_message_value_by_name(msg, "MSGFORMAT", "syslog:rfc3164");
  assert_log_message_has_tag(msg, "syslog.rfc3164_invalid_program");

  log_msg_unref(msg);
}

Test(syslog_format, rfc3164_check_program_ip_address)
{
  const gchar *data = "<189> Feb  3 12:34:56 host 127.0.0.1[pid]: message";
  gsize data_length = strlen(data);

  LogMessage *msg = log_msg_new_empty();

  parse_options.flags |= LP_CHECK_PROGRAM;

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));
  assert_log_message_value_by_name(msg, "HOST", "host");
  assert_log_message_value_by_name(msg, "PROGRAM", "");
  assert_log_message_value_by_name(msg, "PID", "");
  assert_log_message_value_by_name(msg, "MSG", "127.0.0.1[pid]: message");
  assert_log_message_value_by_name(msg, "MSGFORMAT", "syslog:rfc3164");
  assert_log_message_has_tag(msg, "syslog.rfc3164_invalid_program");

  log_msg_unref(msg);
}

Test(syslog_format, rfc3164_error_missing_timestamp)
{
  /* incorrect pri value */
  const gchar *data = "<189> program[pid]: message";
  gsize data_length = strlen(data);

  LogMessage *msg = log_msg_new_empty();

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));
  /* without timestamp, host is not expected */
  assert_log_message_value_by_name(msg, "HOST", "");
  assert_log_message_value_by_name(msg, "PROGRAM", "program");
  assert_log_message_value_by_name(msg, "PID", "pid");
  assert_log_message_value_by_name(msg, "MSG", "message");
  assert_log_message_value_by_name(msg, "MSGFORMAT", "syslog:rfc3164");
  assert_log_message_has_tag(msg, "syslog.missing_timestamp");
  assert_log_message_has_tag(msg, "syslog.rfc3164_missing_header");

  log_msg_unref(msg);
}

static LogMessage *
_parse_tai64n_message(const gchar *data)
{
  LogMessage *msg = log_msg_new_empty();
  gsize problem_position;

  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, strlen(data), &problem_position));
  return msg;
}

Test(syslog_format, rfc3164_tai64n_label_is_parsed_as_timestamp)
{
  parse_options.flags &= ~LP_EXPECT_HOSTNAME;
  parse_options.flags |= LP_NO_PARSE_PROGRAM;

  LogMessage *msg = _parse_tai64n_message("@400000006b12b95d109df994 new msg 786602");

  /* 2026-12-04T13:00:03.278788500Z */
  cr_assert(eq(i64, msg->timestamps[LM_TS_STAMP].ut_sec, 1796389203));
  cr_assert(eq(u32, msg->timestamps[LM_TS_STAMP].ut_usec, 278788));
  assert_log_message_value_by_name(msg, "HOST", "");
  assert_log_message_value_by_name(msg, "PROGRAM", "");
  assert_log_message_value_by_name(msg, "MSG", "new msg 786602");
  assert_log_message_doesnt_have_tag(msg, "syslog.missing_timestamp");
  log_msg_unref(msg);

  msg = _parse_tai64n_message("@400000006b12b95d13d0a3b4 delivery 1212: success: did_1+0+0/");
  cr_assert(eq(i64, msg->timestamps[LM_TS_STAMP].ut_sec, 1796389203));
  cr_assert(eq(u32, msg->timestamps[LM_TS_STAMP].ut_usec, 332440));
  assert_log_message_value_by_name(msg, "MSG", "delivery 1212: success: did_1+0+0/");
  log_msg_unref(msg);
}

Test(syslog_format, rfc3164_tai64n_label_with_default_flags_parses_host_and_program)
{
  LogMessage *msg = _parse_tai64n_message("@400000006b12e75301ff5c34 query 5996 0a110080:de4d:69b9 1 www.syslog-ng.com.");

  cr_assert(eq(i64, msg->timestamps[LM_TS_STAMP].ut_sec, 1796400969));
  cr_assert(eq(u32, msg->timestamps[LM_TS_STAMP].ut_usec, 33512));
  assert_log_message_value_by_name(msg, "HOST", "query");
  assert_log_message_value_by_name(msg, "PROGRAM", "5996");
  assert_log_message_value_by_name(msg, "MSG", "0a110080:de4d:69b9 1 www.syslog-ng.com.");
  log_msg_unref(msg);
}

Test(syslog_format, rfc3164_tai64n_label_with_no_parse_date_is_skipped)
{
  parse_options.flags &= ~LP_EXPECT_HOSTNAME;
  parse_options.flags |= LP_NO_PARSE_PROGRAM | LP_NO_PARSE_DATE;

  LogMessage *msg = log_msg_new_empty();
  msg->timestamps[LM_TS_RECVD].ut_sec = 1234567890;
  gsize problem_position;
  const gchar *data = "@400000006b12b95d109df994 new msg 786602";
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, strlen(data), &problem_position));

  cr_assert(ne(i64, msg->timestamps[LM_TS_STAMP].ut_sec, 1796389203));
  assert_log_message_value_by_name(msg, "MSG", "new msg 786602");
  log_msg_unref(msg);
}

Test(syslog_format, rfc3164_invalid_tai64n_label_is_not_a_timestamp)
{
  parse_options.flags &= ~LP_EXPECT_HOSTNAME;

  /* one digit short */
  LogMessage *msg = _parse_tai64n_message("@400000006b12b95d109df99 new msg 786602");
  assert_log_message_has_tag(msg, "syslog.missing_timestamp");
  assert_log_message_value_by_name(msg, "PROGRAM", "@400000006b12b95d109df99");
  assert_log_message_value_by_name(msg, "MSG", "new msg 786602");
  log_msg_unref(msg);

  /* before 1970 */
  msg = _parse_tai64n_message("@3fffffff00000000109df994 new msg 786602");
  assert_log_message_has_tag(msg, "syslog.missing_timestamp");
  log_msg_unref(msg);
}

Test(syslog_format, rfc5424_error_invalid_timestamp)
{
  const gchar *data = "<189>1 2024-09-16Q11:22:33+02:00 host program pid msgid [foo bar=baz] message";
  gsize data_length = strlen(data);

  parse_options.flags |= LP_SYSLOG_PROTOCOL;
  LogMessage *msg = log_msg_new_empty();

  gsize problem_position;
  cr_assert(not(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position)));
  assert_log_message_value_by_name(msg, "MSGFORMAT", "");
  assert_log_message_has_tag(msg, "syslog.missing_timestamp");

  log_msg_unref(msg);
}

Test(syslog_format, rfc5424_error_invalid_sdata)
{
  const gchar *data = "<189>1 2024-09-16T11:22:33+02:00 host program pid msgid [foo bar=baz message";
  gsize data_length = strlen(data);

  parse_options.flags |= LP_SYSLOG_PROTOCOL;
  LogMessage *msg = log_msg_new_empty();

  gsize problem_position;
  cr_assert(not(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position)));
  assert_log_message_value_by_name(msg, "MSGFORMAT", "");
  assert_log_message_has_tag(msg, "syslog.rfc5424_invalid_sdata");

  log_msg_unref(msg);
}

Test(syslog_format, rfc3164_style_message_when_parsed_as_rfc5424_is_marked_as_such_in_msgformat)
{
  const gchar *data = "<189>Feb  3 12:34:56 host program[pid]: message";
  gsize data_length = strlen(data);

  parse_options.flags |= LP_SYSLOG_PROTOCOL;
  LogMessage *msg = log_msg_new_empty();

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));
  assert_log_message_value_by_name(msg, "HOST", "host");
  assert_log_message_value_by_name(msg, "PROGRAM", "program");
  assert_log_message_value_by_name(msg, "PID", "pid");
  assert_log_message_value_by_name(msg, "MSG", "message");
  assert_log_message_value_by_name(msg, "MSGFORMAT", "syslog:rfc3164");

  log_msg_unref(msg);
}

Test(syslog_format, rfc5424_style_message_when_parsed_as_rfc5424_is_marked_as_such_in_msgformat)
{
  const gchar *data = "<189>1 2024-02-03T12:34:56Z host program pid msgid [foo bar=baz] message";
  gsize data_length = strlen(data);

  parse_options.flags |= LP_SYSLOG_PROTOCOL;
  LogMessage *msg = log_msg_new_empty();

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));
  assert_log_message_value_by_name(msg, "HOST", "host");
  assert_log_message_value_by_name(msg, "PROGRAM", "program");
  assert_log_message_value_by_name(msg, "PID", "pid");
  assert_log_message_value_by_name(msg, "MSGID", "msgid");
  assert_log_message_value_by_name(msg, "MSG", "message");
  assert_log_message_value_by_name(msg, "MSGFORMAT", "syslog:rfc5424");

  log_msg_unref(msg);
}

Test(syslog_format, rfc3164_pri_with_too_many_digits_is_invalid)
{
  const gchar *inputs[] =
  {
    "<1234>Feb  3 12:34:56 host program[pid]: message",
    "<2147483648>Feb  3 12:34:56 host program[pid]: message",
  };

  for (gsize i = 0; i < G_N_ELEMENTS(inputs); i++)
    {
      const gchar *data = inputs[i];
      gsize data_length = strlen(data);

      LogMessage *msg = log_msg_new_empty();

      gsize problem_position;
      cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));
      assert_log_message_value_by_name(msg, "MSG", data);
      assert_log_message_value_by_name(msg, "MSGFORMAT", "syslog:rfc3164");
      assert_log_message_has_tag(msg, "syslog.invalid_pri");

      log_msg_unref(msg);
    }
}

Test(syslog_format, rfc3164_pri_with_up_to_three_digits_is_accepted)
{
  const struct
  {
    const gchar *data;
    gint pri;
  } cases[] =
  {
    { "<13>Feb  3 12:34:56 host program[pid]: message", 13 },
    { "<191>Feb  3 12:34:56 host program[pid]: message", 191 },
    { "<255>Feb  3 12:34:56 host program[pid]: message", 255 },
  };

  for (gsize i = 0; i < G_N_ELEMENTS(cases); i++)
    {
      const gchar *data = cases[i].data;
      gsize data_length = strlen(data);

      LogMessage *msg = log_msg_new_empty();

      gsize problem_position;
      cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));
      cr_assert(eq(int, msg->pri, cases[i].pri));
      assert_log_message_value_by_name(msg, "MSG", "message");
      assert_log_message_value_by_name(msg, "MSGFORMAT", "syslog:rfc3164");

      log_msg_unref(msg);
    }
}

Test(syslog_format, rfc5424_pri_and_version_with_too_many_digits_are_rejected)
{
  const gchar *inputs[] =
  {
    "<1234>1 2024-02-03T12:34:56Z host program pid msgid [foo bar=baz] message",
    "<2147483648>1 2024-02-03T12:34:56Z host program pid msgid [foo bar=baz] message",
    "<189>01 2024-02-03T12:34:56Z host program pid msgid [foo bar=baz] message",
    "<189>0001 2024-02-03T12:34:56Z host program pid msgid [foo bar=baz] message",
    "<189>9999999999 2024-02-03T12:34:56Z host program pid msgid [foo bar=baz] message",
  };

  parse_options.flags |= LP_SYSLOG_PROTOCOL | LP_NO_RFC3164_FALLBACK;

  for (gsize i = 0; i < G_N_ELEMENTS(inputs); i++)
    {
      const gchar *data = inputs[i];
      gsize data_length = strlen(data);

      LogMessage *msg = log_msg_new_empty();

      gsize problem_position;
      cr_assert(not(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position)));

      log_msg_unref(msg);
    }
}

Test(syslog_format, minimal_non_zero_terminated_numeric_message_is_parsed_as_program_name)
{
  const gchar *data = "<189>65536";
  gsize data_length = strlen(data);

  LogMessage *msg = log_msg_new_empty();

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));
  cr_assert(eq(str, log_msg_get_value_by_name(msg, "PROGRAM", NULL), "65536"));

  log_msg_unref(msg);
}

static gboolean
_extract_sdata_into_message_with_prefix(const gchar *sdata, LogMessage **pmsg, const gchar *sdata_prefix)
{
  const guchar *data = (const guchar *) sdata;
  gint data_length = strlen(sdata);
  LogMessage *msg = log_msg_new_empty();
  MsgFormatOptions local_parse_options = {0};

  msg_format_options_defaults(&local_parse_options);
  msg_format_options_set_sdata_prefix(&local_parse_options, sdata_prefix);
  msg_format_options_init(&local_parse_options, cfg);
  gboolean result = _syslog_format_parse_sd(msg, &data, &data_length, &local_parse_options);
  msg_format_options_destroy(&local_parse_options);

  if (pmsg)
    *pmsg = msg;
  else
    log_msg_unref(msg);

  return result;
}

static gboolean
_extract_sdata_into_message(const gchar *sdata, LogMessage **pmsg)
{
  return _extract_sdata_into_message_with_prefix(sdata, pmsg, NULL);
}

Test(syslog_format, test_sdata_dash_means_there_are_no_sdata_elements)
{
  LogMessage *msg;

  cr_assert(_extract_sdata_into_message("-", &msg));
  assert_log_message_value_by_name(msg, "SDATA", "");
  log_msg_unref(msg);
}

Test(syslog_format, test_sdata_parsing_invalid_brackets_are_returned_as_failures)
{
  cr_assert(not(_extract_sdata_into_message("<", NULL)));
  cr_assert(not(_extract_sdata_into_message("[", NULL)));
  cr_assert(not(_extract_sdata_into_message("[]", NULL)));
  cr_assert(not(_extract_sdata_into_message("]", NULL)));
  cr_assert(not(_extract_sdata_into_message("[foobar", NULL)));
}

Test(syslog_format, test_sdata_id_without_param_is_accepted_and_represented_in_sdata)
{
  LogMessage *msg;
  cr_assert(_extract_sdata_into_message("[foobar]", &msg));
  assert_log_message_value_by_name(msg, "SDATA", "[foobar]");
  assert_log_message_value_by_name(msg, ".SDATA.foobar", "");
  log_msg_unref(msg);
}

Test(syslog_format, test_sdata_simple_id_and_param)
{
  LogMessage *msg;
  cr_assert(_extract_sdata_into_message("[foo bar=\"baz\"]", &msg));
  assert_log_message_value_by_name(msg, "SDATA", "[foo bar=\"baz\"]");
  assert_log_message_value_by_name(msg, ".SDATA.foo.bar", "baz");
  log_msg_unref(msg);
}

Test(syslog_format, test_sdata_invalid_sd_id_and_param)
{
  cr_assert(not(_extract_sdata_into_message("[foo= bar=\"baz\"]", NULL)));
  cr_assert(not(_extract_sdata_into_message("[foo\" bar=\"baz\"]", NULL)));
}

Test(syslog_format, test_sdata_invalid_param)
{
  cr_assert(not(_extract_sdata_into_message("[foo bar\"=\"baz\"]", NULL)));
  cr_assert(not(_extract_sdata_into_message("[foo bar]", NULL)));
  cr_assert(not(_extract_sdata_into_message("[foo bar baz]", NULL)));
}

Test(syslog_format, test_sdata_invalid_value)
{
  cr_assert(not(_extract_sdata_into_message("[foo bar=\"]", NULL)));
}

Test(syslog_format, test_sdata_unquoted_value)
{
  LogMessage *msg;

  /* VMWare spits out SDATA like this: [Originator@6876 sub=Vimsvc.ha-eventmgr opID=esxui-13c6-6b16 sid=5214bde6 user=root] */
  cr_assert(_extract_sdata_into_message("[foo bar=baz]", &msg));
  assert_log_message_value_by_name(msg, "SDATA", "[foo bar=\"baz\"]");
  assert_log_message_value_by_name(msg, ".SDATA.foo.bar", "baz");
  log_msg_unref(msg);

  cr_assert(
    _extract_sdata_into_message("[Originator@6876 sub=Vimsvc.ha-eventmgr opID=esxui-13c6-6b16 sid=5214bde6 user=root]",
                                &msg));
  assert_log_message_value_by_name(msg, "SDATA",
                                   "[Originator@6876 sub=\"Vimsvc.ha-eventmgr\" opID=\"esxui-13c6-6b16\" sid=\"5214bde6\" user=\"root\"]");
  assert_log_message_value_by_name(msg, ".SDATA.Originator@6876.sub", "Vimsvc.ha-eventmgr");
  assert_log_message_value_by_name(msg, ".SDATA.Originator@6876.opID", "esxui-13c6-6b16");
  assert_log_message_value_by_name(msg, ".SDATA.Originator@6876.sid", "5214bde6");
  assert_log_message_value_by_name(msg, ".SDATA.Originator@6876.user", "root");
  log_msg_unref(msg);
}

Test(syslog_format, test_sdata_param_value_invalid_escape)
{
  LogMessage *msg;
  cr_assert(_extract_sdata_into_message("[foo bar=\"\\a\"]", &msg));

  /* non-special character follows a backslash.  We extract as if they were
   * normal characters (as the spec), however when we reconstruct the SDATA
   * string, we regenerate it from our internal value, which "fixes" it.
   * This is against the spec, but our approach is to parse and reconstruct
   * and there's no way we can encode errors into our internal
   * representation. There would be not too much value either. */
  assert_log_message_value_by_name(msg, "SDATA", "[foo bar=\"\\\\a\"]");
  assert_log_message_value_by_name(msg, ".SDATA.foo.bar", "\\a");
  log_msg_unref(msg);
}

Test(syslog_format, test_sdata_param_value_escape_quote)
{
  LogMessage *msg;
  cr_assert(_extract_sdata_into_message("[foo bar=\"\\\"\"]", &msg));

  assert_log_message_value_by_name(msg, "SDATA", "[foo bar=\"\\\"\"]");
  assert_log_message_value_by_name(msg, ".SDATA.foo.bar", "\"");
  log_msg_unref(msg);
}

Test(syslog_format, test_sdata_param_value_escape_bracket)
{
  LogMessage *msg;
  cr_assert(_extract_sdata_into_message("[foo bar=\"\\]\"]", &msg));

  assert_log_message_value_by_name(msg, "SDATA", "[foo bar=\"\\]\"]");
  assert_log_message_value_by_name(msg, ".SDATA.foo.bar", "]");
  log_msg_unref(msg);
}

Test(syslog_format, test_sdata_param_value_escape_backslash)
{
  LogMessage *msg;
  cr_assert(_extract_sdata_into_message("[foo bar=\"\\\\\"]", &msg));

  assert_log_message_value_by_name(msg, "SDATA", "[foo bar=\"\\\\\"]");
  assert_log_message_value_by_name(msg, ".SDATA.foo.bar", "\\");
  log_msg_unref(msg);
}

Test(syslog_format, test_sdata_simple_id_and_multiple_params)
{
  LogMessage *msg;
  cr_assert(_extract_sdata_into_message("[foo bar=\"baz\" chew=\"chow\" peek=\"poke\"]", &msg));
  assert_log_message_value_by_name(msg, "SDATA", "[foo bar=\"baz\" chew=\"chow\" peek=\"poke\"]");
  assert_log_message_value_by_name(msg, ".SDATA.foo.bar", "baz");
  assert_log_message_value_by_name(msg, ".SDATA.foo.chew", "chow");
  assert_log_message_value_by_name(msg, ".SDATA.foo.peek", "poke");
  log_msg_unref(msg);
}

Test(syslog_format, test_sdata_enterprise_qualified_id_with_and_multiple_params)
{
  LogMessage *msg;
  cr_assert(_extract_sdata_into_message("[foo@1.2.3.4 bar=\"baz\" chew=\"chow\" peek=\"poke\"]", &msg));
  assert_log_message_value_by_name(msg, "SDATA", "[foo@1.2.3.4 bar=\"baz\" chew=\"chow\" peek=\"poke\"]");
  assert_log_message_value_by_name(msg, ".SDATA.foo@1.2.3.4.bar", "baz");
  assert_log_message_value_by_name(msg, ".SDATA.foo@1.2.3.4.chew", "chow");
  assert_log_message_value_by_name(msg, ".SDATA.foo@1.2.3.4.peek", "poke");
  log_msg_unref(msg);
}

Test(syslog_format, test_sdata_whitespace_around_brackets)
{
  LogMessage *msg;
  cr_assert(_extract_sdata_into_message("[ foo@1.2.3.4 bar=\"baz\" chew=\"chow\" peek=\"poke\" ][bar another=1 ]", &msg));
  assert_log_message_value_by_name(msg, "SDATA",
                                   "[bar another=\"1\"][foo@1.2.3.4 bar=\"baz\" chew=\"chow\" peek=\"poke\"]");
  assert_log_message_value_by_name(msg, ".SDATA.foo@1.2.3.4.bar", "baz");
  assert_log_message_value_by_name(msg, ".SDATA.foo@1.2.3.4.chew", "chow");
  assert_log_message_value_by_name(msg, ".SDATA.foo@1.2.3.4.peek", "poke");
  assert_log_message_value_by_name(msg, ".SDATA.bar.another", "1");
  log_msg_unref(msg);
}

Test(syslog_format, test_sdata_missing_closing_bracket)
{
  cr_assert(not(_extract_sdata_into_message("[foo bar=\"baz\"", NULL)));
}

Test(syslog_format, test_long_sdata)
{
  const gchar *sdata_prefix = ".SDATA.";
  gchar long_sdata[1024] = "[";

  gsize long_sdata_id = 255 - strlen(sdata_prefix);
  memset(long_sdata + 1, 'a', long_sdata_id);
  strcpy(long_sdata + 1 + long_sdata_id, " a=b]");
  cr_expect(not(_extract_sdata_into_message_with_prefix(long_sdata, NULL, sdata_prefix)));

  long_sdata_id -= 1;
  memset(long_sdata + 1, 'a', long_sdata_id);
  strcpy(long_sdata + 1 + long_sdata_id, " a=b]");
  cr_expect(not(_extract_sdata_into_message_with_prefix(long_sdata, NULL, sdata_prefix)));
}

Test(syslog_format, test_frame_checking)
{
  const gchar *data = "5 aaaaa";
  gsize data_length = strlen(data);

  LogMessage *msg = msg_format_construct_message(&parse_options, (const guchar *) data, data_length);

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));

  cr_assert(log_msg_is_tag_by_id(msg, LM_T_SYSLOG_UNEXPECTED_FRAMING));

  log_msg_unref(msg);
}

Test(syslog_format, test_frame_checking_does_not_read_past_digit_only_input)
{
  const guchar data[] = {'1', '2', '3', '4', '5'};
  gsize data_length = sizeof(data);

  LogMessage *msg = msg_format_construct_message(&parse_options, data, data_length);

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, data, data_length, &problem_position));

  cr_assert(not(log_msg_is_tag_by_id(msg, LM_T_SYSLOG_UNEXPECTED_FRAMING)));

  log_msg_unref(msg);
}

Test(syslog_format, test_framing_not_detected_when_frame_length_is_too_long)
{
  const gchar *data = "99999999999 a";
  gsize data_length = strlen(data);

  LogMessage *msg = msg_format_construct_message(&parse_options, (const guchar *) data, data_length);

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));

  cr_assert(not(log_msg_is_tag_by_id(msg, LM_T_SYSLOG_UNEXPECTED_FRAMING)));

  log_msg_unref(msg);
}

Test(syslog_format, test_framing_not_detected_on_input_starting_with_whitespace)
{
  const gchar *data = " non-framed-whitespace";
  gsize data_length = strlen(data);

  LogMessage *msg = msg_format_construct_message(&parse_options, (const guchar *) data, data_length);

  gsize problem_position;
  cr_assert(syslog_format_handler(&parse_options, msg, (const guchar *) data, data_length, &problem_position));

  cr_assert(not(log_msg_is_tag_by_id(msg, LM_T_SYSLOG_UNEXPECTED_FRAMING)));

  log_msg_unref(msg);
}

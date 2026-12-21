/*
 * Copyright (c) 2019 Balabit
 * Copyright (c) 2019 Kokan <kokaipeter@gmail.com>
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
#include "libtest/cr_template.h"
#include "libtest/msg_parse_lib.h"
#include "libtest/config_parse_lib.h"
#include "libtest/mock-logpipe.h"

#include "groupingby.h"
#include "filter/filter-expr-parser.h"
#include "filter/filter-expr.h"
#include "apphook.h"
#include "cfg.h"
#include "scratch-buffers.h"

static LogParser *
_compile_grouping_by(gchar *expr)
{
  LogParser *gby;
  cr_assert(parse_config(expr, LL_CONTEXT_PARSER, NULL, (gpointer *) &gby));
  return gby;
}

static LogMessage *
_create_input_msg(const gchar *prog)
{
  LogMessage *msg = log_msg_new_empty();
  log_msg_set_value_by_name(msg, "key", "thesamekey", -1);
  log_msg_set_value_by_name(msg, "PROGRAM", prog, -1);
  return msg;
}

void
_process_msg(LogParser *parser, const gchar *prog)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;

  LogMessage *msg = _create_input_msg(prog);
  /* NOTE: log_pipe_queue() consumes a reference */
  log_pipe_queue(&parser->super, msg, &path_options);
}


Test(grouping_by, grouping_by_produces_aggregate_as_the_trigger_is_received)
{
  LogPipeMock *capture = log_pipe_mock_new(configuration);
  LogParser *parser = _compile_grouping_by(
                        "grouping-by(key(\"$key\")"
                        "    aggregate("
                        "        value(\"aggr\" \"$(list-slice :-1 $(context-values $PROGRAM))\")"
                        "    )"
                        "    timeout(1)"
                        "    inject-mode(pass-through)"
                        "    trigger(\"$(context-length)\" == \"3\")"
                        ");");

  log_pipe_append(&parser->super, &capture->super);
  cr_assert(log_pipe_init(&capture->super));
  cr_assert(log_pipe_init(&parser->super));

  _process_msg(parser, "first");
  _process_msg(parser, "second");
  _process_msg(parser, "third");

  cr_assert(eq(uint, capture->captured_messages->len, 4));
  assert_log_message_value_by_name(log_pipe_mock_get_message(capture, 0), "PROGRAM", "first");
  assert_log_message_value_by_name(log_pipe_mock_get_message(capture, 1), "PROGRAM", "second");
  /* the aggregate comes before the triggering message */
  assert_log_message_value_by_name(log_pipe_mock_get_message(capture, 2), "aggr", "first,second,third");
  assert_log_message_value_by_name(log_pipe_mock_get_message(capture, 3), "PROGRAM", "third");

  log_pipe_unref(&parser->super);
  log_pipe_unref(&capture->super);
}

Test(grouping_by, grouping_by_adds_prefix_to_name_value_pairs_if_specified)
{
  LogPipeMock *capture = log_pipe_mock_new(configuration);
  LogParser *parser = _compile_grouping_by(
                        "grouping-by(key(\"$key\")"
                        "    aggregate("
                        "        value(\"aggr\" \"$(list-slice :-1 $(context-values $PROGRAM))\")"
                        "    )"
                        "    timeout(1)"
                        "    inject-mode(aggregate-only)"
                        "    prefix('prefix.')"
                        "    trigger(\"$(context-length)\" == \"3\")"
                        ");");

  log_pipe_append(&parser->super, &capture->super);
  cr_assert(log_pipe_init(&capture->super));
  cr_assert(log_pipe_init(&parser->super));

  _process_msg(parser, "first");
  _process_msg(parser, "second");
  _process_msg(parser, "third");

  cr_assert(eq(uint, capture->captured_messages->len, 1));
  /* the aggregate comes before the triggering message */
  assert_log_message_value_by_name(log_pipe_mock_get_message(capture, 0), "prefix.aggr", "first,second,third");

  log_pipe_unref(&parser->super);
  log_pipe_unref(&capture->super);
}

Test(grouping_by, grouping_by_drops_original_messages_if_inject_mode_is_aggregate_only)
{
  LogPipeMock *capture = log_pipe_mock_new(configuration);
  LogParser *parser = _compile_grouping_by(
                        "grouping-by(key(\"$key\")"
                        "    aggregate("
                        "        value(\"aggr\" \"$(list-slice :-1 $(context-values $PROGRAM))\")"
                        "    )"
                        "    timeout(1)"
                        "    inject-mode(aggregate-only)"
                        "    trigger(\"$(context-length)\" == \"3\")"
                        ");");

  log_pipe_append(&parser->super, &capture->super);
  cr_assert(log_pipe_init(&capture->super));
  cr_assert(log_pipe_init(&parser->super));

  _process_msg(parser, "first");
  _process_msg(parser, "second");
  _process_msg(parser, "third");

  cr_assert(eq(uint, capture->captured_messages->len, 1));
  assert_log_message_value_by_name(log_pipe_mock_get_message(capture, 0), "aggr", "first,second,third");

  log_pipe_unref(&parser->super);
  log_pipe_unref(&capture->super);
}

/* the timer wheel refers to the parser while it is initialized: a deinit
 * drops that reference, or the parser and its state keep each other alive */
Test(grouping_by, deinit_releases_the_reference_of_the_timer_wheel)
{
  LogParser *parser = _compile_grouping_by("grouping-by(key(\"$key\") aggregate(value(\"aggr\" \"x\")) timeout(1));");

  cr_assert(log_pipe_init(&parser->super));
  cr_assert_gt(g_atomic_counter_get(&parser->super.ref_cnt), 1);
  cr_assert(log_pipe_deinit(&parser->super));
  cr_assert_eq(g_atomic_counter_get(&parser->super.ref_cnt), 1);

  log_pipe_unref(&parser->super);
}

Test(grouping_by, cfg_persist_name_not_equal)
{
  LogParser *parser = _compile_grouping_by("grouping-by(key(\"$TEMPLATE1\"));");

  gchar *persist_name1 = g_strdup(log_pipe_get_persist_name(&parser->super));
  log_pipe_unref(&parser->super);

  parser = _compile_grouping_by("grouping-by(key(\"$TEMPLATE2\"));");
  gchar *persist_name2 = g_strdup(log_pipe_get_persist_name(&parser->super));
  log_pipe_unref(&parser->super);

  cr_assert(ne(str, persist_name1, persist_name2));

  g_free(persist_name1);
  g_free(persist_name2);
}

Test(grouping_by, cfg_persist_name_equal)
{
  LogParser *parser = _compile_grouping_by("grouping-by(key(\"$TEMPLATE1\"));");
  gchar *persist_name1 = g_strdup(log_pipe_get_persist_name(&parser->super));
  log_pipe_unref(&parser->super);

  parser = _compile_grouping_by("grouping-by(key(\"$TEMPLATE1\"));");
  gchar *persist_name2 = g_strdup(log_pipe_get_persist_name(&parser->super));
  log_pipe_unref(&parser->super);

  cr_assert(eq(str, persist_name1, persist_name2));

  g_free(persist_name1);
  g_free(persist_name2);
}

/*
 * persist names of the instances of a grouping-by() referenced from
 * several places, see log_pipe_get_clone_path()
 */

#define GBY_PARSER_DEFINITION \
  "source s0 { internal(); };\n" \
  "source s1 { internal(); };\n" \
  "source s2 { internal(); };\n" \
  "parser p_gby { grouping-by(key(\"$HOST\") aggregate(value(\"x\" \"y\")) timeout(10)); };\n"

/* the persist names of the grouping-by() instances of @log_paths, in the
 * order they were compiled in, as a single string: "name1|name2|..." */
static gchar *
_compile_persist_names(const gchar *log_paths)
{
  cfg_free(configuration);
  configuration = cfg_new_snippet();
  cfg_load_module(configuration, "basicfuncs");
  cfg_load_module(configuration, "correlation");

  gchar *config = g_strconcat(GBY_PARSER_DEFINITION, log_paths, NULL);
  cr_assert(parse_config(config, LL_CONTEXT_ROOT, NULL, NULL), "%s", config);
  g_free(config);
  cr_assert(cfg_tree_compile(&configuration->tree));

  GString *names = g_string_new("");
  GPtrArray *pipes = configuration->tree.initialized_pipes;
  for (guint i = 0; i < pipes->len; i++)
    {
      LogPipe *pipe = g_ptr_array_index(pipes, i);
      const gchar *persist_name = log_pipe_get_persist_name(pipe);

      if (!persist_name || !g_str_has_prefix(persist_name, "grouping-by("))
        continue;
      if (names->len)
        g_string_append_c(names, '|');
      g_string_append(names, persist_name);
    }
  return g_string_free(names, FALSE);
}

#define GBY_NAME "grouping-by($HOST,scope=0)"

Test(grouping_by, single_instance_has_no_path_in_its_persist_name)
{
  gchar *names = _compile_persist_names("log { source(s1); parser(p_gby); };\n");

  cr_assert_str_eq(names, GBY_NAME);
  g_free(names);
}

Test(grouping_by, instances_are_told_apart_by_the_pipes_before_them)
{
  gchar *names = _compile_persist_names("log { source(s1); parser(p_gby); };\n"
                                        "log { source(s2); parser(p_gby); };\n");

  cr_assert_str_eq(names,
                   GBY_NAME "(path=source(s1)>parser(p_gby)>parser)|"
                   GBY_NAME "(path=source(s2)>parser(p_gby)>parser)");
  g_free(names);
}

Test(grouping_by, instance_keeps_its_persist_name_when_a_reference_is_added_before_it)
{
  gchar *before = _compile_persist_names("log { source(s1); parser(p_gby); };\n"
                                         "log { source(s2); parser(p_gby); };\n");
  gchar *after = _compile_persist_names("log { source(s0); parser(p_gby); };\n"
                                        "log { source(s1); parser(p_gby); };\n"
                                        "log { source(s2); parser(p_gby); };\n");

  /* the clone that used to be the first one keeps its state */
  gchar *expected = g_strconcat(GBY_NAME "(path=source(s0)>parser(p_gby)>parser)|", before, NULL);
  cr_assert_str_eq(after, expected);

  g_free(expected);
  g_free(before);
  g_free(after);
}

Test(grouping_by, branches_of_a_conditional_and_a_junction_have_paths_of_their_own)
{
  gchar *names = _compile_persist_names("log { source(s1);\n"
                                        "  if { parser(p_gby); } else { parser(p_gby); };\n"
                                        "  junction {\n"
                                        "    channel { parser(p_gby); };\n"
                                        "    channel { rewrite { set(\"x\" value(\"y\")); }; parser(p_gby); };\n"
                                        "  };\n"
                                        "  parser(p_gby);\n"
                                        "};\n");

  cr_assert_str_eq(names,
                   GBY_NAME "(path=source(s1)>if>parser(p_gby)>parser)|"
                   GBY_NAME "(path=source(s1)>else>parser(p_gby)>parser)|"
                   GBY_NAME "(path=source(s1)>conditional>parser(p_gby)>parser)|"
                   GBY_NAME "(path=source(s1)>conditional>rewrite>parser(p_gby)>parser)|"
                   GBY_NAME "(path=source(s1)>conditional>junction>parser(p_gby)>parser)");
  g_free(names);
}

Test(grouping_by, instances_at_the_same_path_are_numbered)
{
  gchar *names = _compile_persist_names("log { source(s1); parser(p_gby); destination { }; };\n"
                                        "log { source(s1); parser(p_gby); };\n");

  cr_assert_str_eq(names,
                   GBY_NAME "(path=source(s1)>parser(p_gby)>parser)|"
                   GBY_NAME "(path=source(s1)>parser(p_gby)>parser#1)");
  g_free(names);
}

Test(grouping_by, named_log_path_is_part_of_the_path)
{
  gchar *names = _compile_persist_names("log first { source(s1); parser(p_gby); };\n"
                                        "log second { source(s1); parser(p_gby); };\n");

  cr_assert_str_eq(names,
                   GBY_NAME "(path=log(first)>source(s1)>parser(p_gby)>parser)|"
                   GBY_NAME "(path=log(second)>source(s1)>parser(p_gby)>parser)");
  g_free(names);
}

static void
setup(void)
{
  app_startup();
  configuration = cfg_new_snippet();
  cfg_load_module(configuration, "basicfuncs");
  cfg_load_module(configuration, "correlation");
}

static void
teardown(void)
{
  scratch_buffers_explicit_gc();
  cfg_free(configuration);
  app_shutdown();
}

TestSuite(grouping_by, .init = setup, .fini = teardown);

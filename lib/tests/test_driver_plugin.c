/*
 * Copyright (c) 2026 Axoflow
 * Copyright (c) 2026 Balazs Scheidler <balazs.scheidler@axoflow.com>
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

#include "driver.h"
#include "cfg.h"
#include "apphook.h"

/* records the order of the lifecycle events of a driver and its plugins */
static GString *events;

typedef struct _TestPlugin
{
  LogDriverPlugin super;
  gboolean fail_init;
} TestPlugin;

static gboolean
_plugin_attach(LogDriverPlugin *s, LogDriver *d)
{
  g_string_append_printf(events, "%s.attach;", s->name);
  return TRUE;
}

static void
_plugin_detach(LogDriverPlugin *s, LogDriver *d)
{
  g_string_append_printf(events, "%s.detach;", s->name);
}

static gboolean
_plugin_init(LogDriverPlugin *s, LogDriver *d)
{
  TestPlugin *self = (TestPlugin *) s;

  g_string_append_printf(events, "%s.init;", s->name);
  return !self->fail_init;
}

static void
_plugin_deinit(LogDriverPlugin *s, LogDriver *d)
{
  g_string_append_printf(events, "%s.deinit;", s->name);
}

static TestPlugin *
_plugin_new(const gchar *name, gboolean fail_init)
{
  TestPlugin *self = g_new0(TestPlugin, 1);

  log_driver_plugin_init_instance(&self->super, name);
  self->super.attach = _plugin_attach;
  self->super.detach = _plugin_detach;
  self->super.init = _plugin_init;
  self->super.deinit = _plugin_deinit;
  self->fail_init = fail_init;
  return self;
}

static gboolean
_driver_init(LogPipe *s)
{
  g_string_append(events, "driver.init;");
  return log_dest_driver_init_method(s);
}

static gboolean
_driver_deinit(LogPipe *s)
{
  g_string_append(events, "driver.deinit;");
  return log_dest_driver_deinit_method(s);
}

static GlobalConfig *cfg;

static LogDestDriver *
_driver_new(void)
{
  LogDestDriver *self = g_new0(LogDestDriver, 1);

  log_dest_driver_init_instance(self, cfg);
  self->super.super.init = _driver_init;
  self->super.super.deinit = _driver_deinit;
  self->super.super.free_fn = log_dest_driver_free;
  return self;
}

static void
_assert_events(const gchar *expected)
{
  cr_assert_str_eq(events->str, expected);
  g_string_truncate(events, 0);
}

Test(driver_plugin, plugins_are_initialized_after_the_driver_and_deinitialized_before_it)
{
  LogDestDriver *dd = _driver_new();
  log_driver_add_plugin(&dd->super, &_plugin_new("a", FALSE)->super);
  log_driver_add_plugin(&dd->super, &_plugin_new("b", FALSE)->super);

  cr_assert(log_pipe_init(&dd->super.super));
  _assert_events("a.attach;b.attach;driver.init;a.init;b.init;");

  cr_assert(log_pipe_deinit(&dd->super.super));
  _assert_events("a.deinit;b.deinit;driver.deinit;a.detach;b.detach;");

  log_pipe_unref(&dd->super.super);
}

Test(driver_plugin, a_failing_plugin_init_fails_the_driver)
{
  LogDestDriver *dd = _driver_new();
  log_driver_add_plugin(&dd->super, &_plugin_new("a", FALSE)->super);
  log_driver_add_plugin(&dd->super, &_plugin_new("b", TRUE)->super);
  log_driver_add_plugin(&dd->super, &_plugin_new("c", FALSE)->super);

  cr_assert_not(log_pipe_init(&dd->super.super));
  _assert_events("a.attach;b.attach;c.attach;driver.init;a.init;b.init;a.deinit;"
                 "driver.deinit;a.detach;b.detach;c.detach;");

  /* not initialized, nothing to deinit */
  cr_assert(log_pipe_deinit(&dd->super.super));
  _assert_events("");

  log_pipe_unref(&dd->super.super);
}

static void
setup(void)
{
  app_startup();
  cfg = cfg_new_snippet();
  events = g_string_new("");
}

static void
teardown(void)
{
  g_string_free(events, TRUE);
  cfg_free(cfg);
  app_shutdown();
}

TestSuite(driver_plugin, .init = setup, .fini = teardown);

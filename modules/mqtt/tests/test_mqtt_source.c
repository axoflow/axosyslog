/*
 * Copyright (c) 2026 firmansyahgavine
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

#include "apphook.h"
#include "cfg.h"
#include "mqtt-source.h"

#include <string.h>

static void
_assert_message(LogDriver *driver, const gchar *payload, const gchar *topic,
                const gchar *expected_message, gssize expected_topic_length)
{
  LogMessage *msg = mqtt_sd_construct_message((MQTTSourceDriver *) driver, payload, strlen(payload),
                                              topic, strlen(topic));
  gssize topic_length = 0;

  cr_assert_str_eq(log_msg_get_value(msg, LM_V_MESSAGE, NULL), expected_message);
  log_msg_get_value(msg, log_msg_get_value_handle("MQTT_TOPIC"), &topic_length);
  cr_assert_eq(topic_length, expected_topic_length);
  log_msg_unref(msg);
}

Test(mqtt_source, log_msg_size_trims_the_payload)
{
  LogDriver *driver = mqtt_sd_new(configuration);

  mqtt_sd_set_log_msg_size(driver, 5);

  _assert_message(driver, "123", "topic", "123", 5);
  _assert_message(driver, "12345", "topic", "12345", 5);
  _assert_message(driver, "1234567890", "topic", "12345", 5);

  log_pipe_unref(&driver->super);
}

Test(mqtt_source, topic_is_capped_at_a_fixed_length)
{
  LogDriver *driver = mqtt_sd_new(configuration);
  static gchar long_topic[8192 + 1];

  memset(long_topic, 'a', sizeof(long_topic) - 1);

  _assert_message(driver, "123", long_topic, "123", 4096);

  log_pipe_unref(&driver->super);
}

static void
setup(void)
{
  app_startup();
  configuration = cfg_new_snippet();
}

static void
teardown(void)
{
  cfg_free(configuration);
  app_shutdown();
}

TestSuite(mqtt_source, .init = setup, .fini = teardown);

/*
 * Copyright (c) 2026 One Identity
 * Copyright (c) 2026 Hofi <hofione@gmail.com>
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
#include <criterion/parameterized.h>

#include "libtest/grab-logging.h"
#include "libtest/persist_lib.h"

#include "kafka-source-driver.h"
#include "kafka-source-persist.h"
#include "kafka-props.h"
#include "apphook.h"
#include "ack-tracker/bookmark.h"
#include "persistable-state-header.h"

/*
 * Criterion parameter payloads must be self-contained here.
 * We use fixed-size arrays (not pointers) to avoid pointer invalidation across
 * worker process boundaries on macOS
 */
struct option_string_test_params
{
  gchar value[64];
};

struct topic_partition_test_params
{
  gchar topic[256];
  gchar partitions[64];
};

static void
setup(void)
{
  app_startup();
  configuration = cfg_new_snippet();
  start_grabbing_messages();
}

static void
teardown(void)
{
  stop_grabbing_messages();
  cfg_free(configuration);
  app_shutdown();
}

TestSuite(kafka_source, .init = setup, .fini = teardown);

/* ******************
 *  strategy-hint()
 * ******************/

ParameterizedTestParameters(kafka_source, valid_strategy_hint_tests)
{
  static struct option_string_test_params params[] =
  {
    {"subscribe"},
    {"assign"},
  };

  return cr_make_param_array(struct option_string_test_params, params, G_N_ELEMENTS(params));
}

ParameterizedTest(struct option_string_test_params *param, kafka_source, valid_strategy_hint_tests)
{
  LogDriver *driver = kafka_sd_new(configuration);
  cr_assert_eq(kafka_sd_set_strategy_hint(driver, param->value), TRUE,
               "expected `%s` to be a valid strategy-hint", param->value);
  log_pipe_unref(&driver->super);
}

ParameterizedTestParameters(kafka_source, invalid_strategy_hint_tests)
{
  static struct option_string_test_params params[] =
  {
    {""},
    {"foo"},
    {"SUBSCRIBE"},
    {"Assign"},
  };

  return cr_make_param_array(struct option_string_test_params, params, G_N_ELEMENTS(params));
}

ParameterizedTest(struct option_string_test_params *param, kafka_source, invalid_strategy_hint_tests)
{
  LogDriver *driver = kafka_sd_new(configuration);
  cr_assert_eq(kafka_sd_set_strategy_hint(driver, param->value), FALSE,
               "expected `%s` to be an invalid strategy-hint", param->value);
  log_pipe_unref(&driver->super);
}

Test(kafka_source, set_strategy_hint_null_is_rejected)
{
  LogDriver *driver = kafka_sd_new(configuration);
  cr_assert_not(kafka_sd_set_strategy_hint(driver, NULL));
  log_pipe_unref(&driver->super);
}

/* ****************
 *  persist-store()
 * ****************/

ParameterizedTestParameters(kafka_source, valid_persist_store_tests)
{
  static struct option_string_test_params params[] =
  {
    {"local"},
    {"remote"},
  };

  return cr_make_param_array(struct option_string_test_params, params, G_N_ELEMENTS(params));
}

ParameterizedTest(struct option_string_test_params *param, kafka_source, valid_persist_store_tests)
{
  LogDriver *driver = kafka_sd_new(configuration);
  cr_assert_eq(kafka_sd_set_persis_store(driver, param->value), TRUE,
               "expected `%s` to be a valid persist-store", param->value);
  log_pipe_unref(&driver->super);
}

ParameterizedTestParameters(kafka_source, invalid_persist_store_tests)
{
  static struct option_string_test_params params[] =
  {
    {""},
    {"foo"},
    {"LOCAL"},
    {"Remote"},
  };

  return cr_make_param_array(struct option_string_test_params, params, G_N_ELEMENTS(params));
}

ParameterizedTest(struct option_string_test_params *param, kafka_source, invalid_persist_store_tests)
{
  LogDriver *driver = kafka_sd_new(configuration);
  cr_assert_eq(kafka_sd_set_persis_store(driver, param->value), FALSE,
               "expected `%s` to be an invalid persist-store", param->value);
  log_pipe_unref(&driver->super);
}

Test(kafka_source, set_persis_store_null_is_rejected)
{
  LogDriver *driver = kafka_sd_new(configuration);
  cr_assert_not(kafka_sd_set_persis_store(driver, NULL));
  log_pipe_unref(&driver->super);
}

/* ************
 *  logging()
 * ************
 *
 * kafka_sd_set_logging() matches values case-insensitively
 * (via g_ascii_strcasecmp in kafka_string_to_logging).
 */

ParameterizedTestParameters(kafka_source, valid_logging_tests)
{
  static struct option_string_test_params params[] =
  {
    {"disabled"},
    {"kafka"},
    {"trace"},
    {"Disabled"},
    {"KAFKA"},
    {"TrAcE"},
  };

  return cr_make_param_array(struct option_string_test_params, params, G_N_ELEMENTS(params));
}

ParameterizedTest(struct option_string_test_params *param, kafka_source, valid_logging_tests)
{
  LogDriver *driver = kafka_sd_new(configuration);
  cr_assert_eq(kafka_sd_set_logging(driver, param->value), TRUE,
               "expected `%s` to be a valid logging value", param->value);
  log_pipe_unref(&driver->super);
}

ParameterizedTestParameters(kafka_source, invalid_logging_tests)
{
  static struct option_string_test_params params[] =
  {
    {""},
    {"foo"},
    {"info"},
    {"debug"},
  };

  return cr_make_param_array(struct option_string_test_params, params, G_N_ELEMENTS(params));
}

ParameterizedTest(struct option_string_test_params *param, kafka_source, invalid_logging_tests)
{
  LogDriver *driver = kafka_sd_new(configuration);
  cr_assert_eq(kafka_sd_set_logging(driver, param->value), FALSE,
               "expected `%s` to be an invalid logging value", param->value);
  log_pipe_unref(&driver->super);
}

Test(kafka_source, set_logging_null_is_rejected)
{
  /* Pins the kafka_string_to_logging() NULL-guard: before that fix
   * g_ascii_strcasecmp(NULL, ...) would crash. Symmetric with
   * set_strategy_hint_null_is_rejected / set_persis_store_null_is_rejected. */
  LogDriver *driver = kafka_sd_new(configuration);
  cr_assert_not(kafka_sd_set_logging(driver, NULL));
  log_pipe_unref(&driver->super);
}

/* **************************
 *  state-update-timeout()
 * **************************/

Test(kafka_source, state_update_timeout_below_minimum_is_raised_with_a_warning)
{
  LogDriver *driver = kafka_sd_new(configuration);
  KafkaSourceDriver *self = (KafkaSourceDriver *) driver;

  kafka_sd_set_state_update_timeout(driver, KAFKA_STATE_UPDATE_TIMEOUT_MIN - 1);
  cr_assert_eq(self->options.state_update_timeout, KAFKA_STATE_UPDATE_TIMEOUT_MIN);
  assert_grabbed_log_contains("kafka: state-update-timeout() is below the minimum");

  kafka_sd_set_state_update_timeout(driver, KAFKA_STATE_UPDATE_TIMEOUT_MIN);
  cr_assert_eq(self->options.state_update_timeout, KAFKA_STATE_UPDATE_TIMEOUT_MIN);
  kafka_sd_set_state_update_timeout(driver, 2 * KAFKA_STATE_UPDATE_TIMEOUT_MIN);
  cr_assert_eq(self->options.state_update_timeout, 2 * KAFKA_STATE_UPDATE_TIMEOUT_MIN);

  log_pipe_unref(&driver->super);
}

/* ************************
 *  Persist entry name
 * ************************
 *
 * kafka_source_persist_format_name() builds the hash key the driver finds the
 * KafkaSourcePersist instances by (see _find_persist() /
 * _partitions_persists_create() in kafka-source-driver.c), and the persist
 * entry name used up to 4.31. Any change to the "<topic>#<partition>" format
 * would silently break moving those entries for upgraded users.
 */

struct persist_name_test_params
{
  gchar topic[256];
  int32_t partition;
  gchar expected[MAX_KAFKA_PARTITION_KEY_NAME_LEN];
};

ParameterizedTestParameters(kafka_source, persist_format_name_tests)
{
  static struct persist_name_test_params params[] =
  {
    {"plain",                0,          "plain#0"},
    {"plain",                -1,         "plain#-1"},
    {"topic.a",              42,         "topic.a#42"},
    {"with-dashes_and.dots", 2147483647, "with-dashes_and.dots#2147483647"},
  };

  return cr_make_param_array(struct persist_name_test_params, params, G_N_ELEMENTS(params));
}

ParameterizedTest(struct persist_name_test_params *param, kafka_source, persist_format_name_tests)
{
  gchar buf[MAX_KAFKA_PARTITION_KEY_NAME_LEN];
  gchar *result = kafka_source_persist_format_name(param->topic, param->partition, buf, sizeof(buf));

  cr_assert_eq(result, buf, "expected return value to point to the destination buffer");
  cr_assert_str_eq(buf, param->expected,
                   "expected key for topic=`%s` partition=%d to be `%s`, got `%s`",
                   param->topic, param->partition, param->expected, buf);
}

Test(kafka_source, persist_format_name_truncates_into_buffer)
{
  gchar fits[8]; /* exactly fits "abc#42\0" */
  kafka_source_persist_format_name("abc", 42, fits, sizeof(fits));
  cr_assert_str_eq(fits, "abc#42");

  /* g_snprintf truncates the formatted output to fit the buffer (left-anchored,
   * right-truncated) and always null-terminates. Pin both properties — a silent
   * change to either would corrupt persist entry names for upgraded users. */
  gchar small[4]; /* forces truncation: "abc\0" */
  kafka_source_persist_format_name("abc", 42, small, sizeof(small));
  cr_assert_eq(strlen(small), sizeof(small) - 1,
               "g_snprintf must truncate and null-terminate within the buffer");
  cr_assert_str_eq(small, "abc",
                   "truncation must be right-side: keep the prefix, drop the tail");
}

/* ***********
 *  topic()
 * ***********
 *
 * topic() takes a list of KafkaProperty entries where name=topic and
 * value=comma-separated partition numbers (or "-1" for all partitions).
 * Ownership of the list passes to the driver on every call regardless of
 * the return value, so the cleanup happens via kafka_sd_options_destroy().
 */

static GList *
_topic_list_append(GList *list, const gchar *topic, const gchar *partitions)
{
  return g_list_append(list, kafka_property_new(topic, partitions));
}

ParameterizedTestParameters(kafka_source, set_topics_valid_tests)
{
  static struct topic_partition_test_params params[] =
  {
    {"plain-topic", "0"},
    {"plain-topic", "0,1,2"},
    {"plain-topic", "-1"},
    /* '^' marks a regex pattern, as rd_kafka_subscribe() defines it */
    {"^prefix_[0-9]+$", "-1"},
    {"^topic.*", "-1"},
    {"^(foo|bar)", "0"},
    /* normalization: whitespace around partition tokens is stripped */
    {"plain-topic", "0, 1 , 2"},
    /* normalization: partitions are sorted internally */
    {"plain-topic", "2,1,0"},
    /* normalization: duplicate partition numbers are silently dropped */
    {"plain-topic", "0,1,1,2"},
    /* the largest partition number Kafka has (int32) */
    {"plain-topic", "2147483647"},
    {"plain-topic", "0,2147483647"},
  };

  return cr_make_param_array(struct topic_partition_test_params, params, G_N_ELEMENTS(params));
}

ParameterizedTest(struct topic_partition_test_params *param, kafka_source, set_topics_valid_tests)
{
  LogDriver *driver = kafka_sd_new(configuration);
  GList *topics = _topic_list_append(NULL, param->topic, param->partitions);

  cr_assert_eq(kafka_sd_set_topics(driver, topics), TRUE,
               "expected topic=`%s` partitions=`%s` to be accepted",
               param->topic, param->partitions);

  log_pipe_unref(&driver->super);
}

ParameterizedTestParameters(kafka_source, set_topics_invalid_tests)
{
  static struct topic_partition_test_params params[] =
  {
    /* malformed partition spec */
    {"plain-topic", "foo"},
    {"plain-topic", "0,foo"},
    {"plain-topic", ""},
    /* whitespace-only partition spec (all-empty after strip) */
    {"plain-topic", "   "},
    /* comma-only partition spec (each token empty after strip) */
    {"plain-topic", ", ,"},
    /* "all" cannot be mixed with specific partitions */
    {"plain-topic", "-1,0"},
    /* partition number below RD_KAFKA_PARTITION_UA (-1) */
    {"plain-topic", "-2"},
    /* out of the 32-bit range, must not wrap to partition 0 or to -1 (all) */
    {"plain-topic", "4294967296"},
    {"plain-topic", "4294967295"},
    /* without the '^' prefix a topic is a literal name, regex syntax is illegal in it */
    {"topic.*", "0"},
    {"foo|bar", "0"},
    {"[bad", "0"},
    {"(bad", "0"},
    /* '^' patterns must compile as extended regular expressions */
    {"^[bad", "0"},
    {"^(bad", "0"},
    {"^a{2", "0"},
    /* empty topic name */
    {"", "0"},
  };

  return cr_make_param_array(struct topic_partition_test_params, params, G_N_ELEMENTS(params));
}

ParameterizedTest(struct topic_partition_test_params *param, kafka_source, set_topics_invalid_tests)
{
  LogDriver *driver = kafka_sd_new(configuration);
  GList *topics = _topic_list_append(NULL, param->topic, param->partitions);

  cr_assert_eq(kafka_sd_set_topics(driver, topics), FALSE,
               "expected topic=`%s` partitions=`%s` to be rejected",
               param->topic, param->partitions);

  log_pipe_unref(&driver->super);
}

Test(kafka_source, set_topics_empty_list_is_rejected)
{
  LogDriver *driver = kafka_sd_new(configuration);

  cr_assert_not(kafka_sd_set_topics(driver, NULL));

  log_pipe_unref(&driver->super);
}

Test(kafka_source, set_topics_recall_replaces_previous_list)
{
  LogDriver *driver = kafka_sd_new(configuration);

  cr_assert(kafka_sd_set_topics(driver, _topic_list_append(NULL, "first-topic", "0")));

  /* Re-call with a different valid list: previous list must be freed cleanly. */
  cr_assert(kafka_sd_set_topics(driver, _topic_list_append(NULL, "second-topic", "1,2")));

  /* Re-call with an invalid list still returns FALSE even when valid topics
   * are already set; the driver replaces the stored list regardless. */
  cr_assert_not(kafka_sd_set_topics(driver, _topic_list_append(NULL, "third-topic", "foo")));

  log_pipe_unref(&driver->super);
}

Test(kafka_source, set_topics_mixed_valid_invalid_rejected)
{
  /* The first (valid) entry is processed and prepended to the local
   * requested_topics list; the second entry's failure must trigger the
   * partial-list cleanup path in _check_and_apply_topics without leaking. */
  LogDriver *driver = kafka_sd_new(configuration);
  GList *topics = _topic_list_append(NULL, "valid-topic", "0");
  topics = _topic_list_append(topics, "bad-spec", "foo");

  cr_assert_not(kafka_sd_set_topics(driver, topics));

  log_pipe_unref(&driver->super);
}

Test(kafka_source, set_topics_recovers_after_failed_call)
{
  /* A failed set_topics() still stores the rejected list internally; a
   * subsequent valid set_topics() must replace it cleanly and succeed. */
  LogDriver *driver = kafka_sd_new(configuration);

  cr_assert_not(kafka_sd_set_topics(driver, _topic_list_append(NULL, "bad-spec", "foo")));
  cr_assert(kafka_sd_set_topics(driver, _topic_list_append(NULL, "good-topic", "0")));

  log_pipe_unref(&driver->super);
}

Test(kafka_source, set_topics_with_duplicate_entries_is_accepted)
{
  /* Duplicates are silently deduplicated at apply time (init), not by the
   * setter. set_topics() must accept the list as-is. */
  LogDriver *driver = kafka_sd_new(configuration);
  GList *topics = _topic_list_append(NULL, "dup-topic", "0");
  topics = _topic_list_append(topics, "dup-topic", "0");

  cr_assert(kafka_sd_set_topics(driver, topics));

  log_pipe_unref(&driver->super);
}

Test(kafka_source, set_topics_empty_topic_name_emits_error_log)
{
  LogDriver *driver = kafka_sd_new(configuration);
  GList *topics = _topic_list_append(NULL, "", "0");

  cr_assert_not(kafka_sd_set_topics(driver, topics));
  assert_grabbed_log_contains("kafka: invalid topic name in the requested topics list");
  /* the grabbed log escapes the apostrophe in "can't", so stop before it */
  assert_grabbed_log_contains("topic name is illegal, it can");

  log_pipe_unref(&driver->super);
}

Test(kafka_source, set_topics_bad_pattern_emits_error_log_with_the_regex_error)
{
  LogDriver *driver = kafka_sd_new(configuration);
  GList *topics = _topic_list_append(NULL, "^[bad", "0");

  cr_assert_not(kafka_sd_set_topics(driver, topics));
  assert_grabbed_log_contains("kafka: invalid topic name in the requested topics list");
  assert_grabbed_log_contains("badly formatted regex pattern: ");

  log_pipe_unref(&driver->super);
}

Test(kafka_source, set_topics_unanchored_regex_emits_error_log_with_a_hint)
{
  /* "topic.*" compiles as a regex but rd_kafka_subscribe() would take it as
   * a literal name, so it is rejected as a name, pointing at the '^' prefix */
  LogDriver *driver = kafka_sd_new(configuration);
  GList *topics = _topic_list_append(NULL, "topic.*", "0");

  cr_assert_not(kafka_sd_set_topics(driver, topics));
  assert_grabbed_log_contains("kafka: invalid topic name in the requested topics list");
  /* the grabbed log escapes the quotes around ^, so stop before them */
  assert_grabbed_log_contains("characters other than pattern [-._a-zA-Z0-9]+, a regex pattern must start with ");

  log_pipe_unref(&driver->super);
}

/* ***************************
 *  Mandatory option handling
 * ***************************/

static void
_set_one_topic(LogDriver *driver, const gchar *topic, const gchar *partitions)
{
  GList *topics = _topic_list_append(NULL, topic, partitions);
  cr_assert(kafka_sd_set_topics(driver, topics));
}

Test(kafka_source, test_topic_is_mandatory)
{
  LogDriver *driver = kafka_sd_new(configuration);
  kafka_sd_set_bootstrap_servers(driver, "localhost:9092");

  cr_assert_not(log_pipe_init(&driver->super));
  assert_grabbed_log_contains("kafka: the topic() argument is required for kafka source");

  log_pipe_deinit(&driver->super);
  log_pipe_unref(&driver->super);
}

Test(kafka_source, test_bootstrap_server_is_mandatory)
{
  LogDriver *driver = kafka_sd_new(configuration);
  _set_one_topic(driver, "default-test-topic", "0");

  cr_assert_not(log_pipe_init(&driver->super));
  assert_grabbed_log_contains("kafka: the bootstrap-servers() option is required for kafka source");

  log_pipe_deinit(&driver->super);
  log_pipe_unref(&driver->super);
}

static void
_assert_parsed_message(LogDriver *driver, const gchar *payload, const gchar *expected_message)
{
  LogMessage *msg = kafka_sd_parse_payload((KafkaSourceDriver *) driver, "topic", (const guchar *) payload,
                                           strlen(payload));

  cr_assert_str_eq(log_msg_get_value(msg, LM_V_MESSAGE, NULL), expected_message);
  cr_assert_eq(log_msg_is_tag_by_id(msg, LM_T_MSG_TRUNCATED), strlen(expected_message) < strlen(payload));
  log_msg_unref(msg);
}

Test(kafka_source, log_msg_size_trims_the_payload)
{
  LogDriver *driver = kafka_sd_new(configuration);
  MsgFormatOptions *format_options = ((KafkaSourceDriver *) driver)->options.format_options;

  /* no-parse never calls the handler, but msg_format_parse() needs one */
  static MsgFormatHandler raw_format_handler;

  msg_format_options_process_flag(format_options, "no-parse");
  msg_format_options_init(format_options, configuration);
  format_options->format_handler = &raw_format_handler;
  kafka_sd_set_log_msg_size(driver, 5);

  /* the driver registers the counter at partition assignment, which these tests never run */
  StatsCounterItem counter = {0};
  GHashTable *stats_topic_message_truncated = g_hash_table_new(g_str_hash, g_str_equal);
  g_hash_table_insert(stats_topic_message_truncated, "topic", &counter);
  ((KafkaSourceDriver *) driver)->stats_topic_message_truncated = stats_topic_message_truncated;

  _assert_parsed_message(driver, "12345", "12345");
  cr_assert_eq(stats_counter_get(&counter), 0);
  _assert_parsed_message(driver, "1234567890", "12345");
  cr_assert_eq(stats_counter_get(&counter), 1);

  ((KafkaSourceDriver *) driver)->stats_topic_message_truncated = NULL;
  g_hash_table_destroy(stats_topic_message_truncated);
  log_pipe_unref(&driver->super);
}

/*
 * NOTE: A "happy path" init test (topic + bootstrap-servers set) is intentionally
 * omitted here. Unlike LogThreadedDestDriver, a successful LogThreadedSourceDriver
 * init constructs the librdkafka client and its background threads, which require
 * a fully initialised main loop to tear down cleanly during deinit
 * (see lib/logthrsource/tests/test_logthrsourcedrv.c for the full pattern).
 * That belongs in an integration/light test, not a unit test.
 */

/* ******************
 *  offset tracker
 * ******************/

static KafkaSourceDriver *
_new_driver(const gchar *persist_name)
{
  KafkaSourceDriver *driver = (KafkaSourceDriver *) kafka_sd_new(configuration);
  /* kafka_sd_init() sets it in production; these tests never init the driver */
  driver->persist_name = g_strdup(persist_name);
  return driver;
}

static void
_ack_offset(KafkaSourcePersist *persist, PersistState *state, int64_t offset)
{
  Bookmark bookmark = { .persist_state = state };

  kafka_source_persist_fill_bookmark(persist, &bookmark, offset);
  bookmark.save(&bookmark);
}

static guint8
_persist_entry_version(PersistState *state, const gchar *persist_name)
{
  gsize size;
  guint8 version;
  PersistEntryHandle handle = persist_state_lookup_entry(state, persist_name, &size, &version);
  cr_assert(handle);

  PersistableStateHeader *header = persist_state_map_entry(state, handle);
  guint8 header_version = header->version;
  persist_state_unmap_entry(state, handle);
  return header_version;
}

/* A persist entry written by a newer version, or a corrupted one, is replaced with a fresh entry. */
Test(kafka_source, persist_with_unknown_version_is_replaced)
{
  const gchar *persist_file = "test_kafka_persist_version.persist";

  unlink(persist_file);
  PersistState *state = persist_state_new(persist_file);
  cr_assert(persist_state_start(state));

  KafkaSourceDriver *driver = _new_driver("kafka.test");
  gchar *persist_name = kafka_source_persist_format_entry_name(driver, "topic", 0);
  KafkaSourcePersist *persist = kafka_source_persist_new(driver);
  cr_assert(kafka_source_persist_init(persist, state, "topic", 0, RD_KAFKA_OFFSET_STORED, FALSE));
  kafka_source_persist_unref(persist);

  gsize size;
  guint8 version;
  PersistEntryHandle handle = persist_state_lookup_entry(state, persist_name, &size, &version);
  PersistableStateHeader *header = persist_state_map_entry(state, handle);
  header->version = 99;
  persist_state_unmap_entry(state, handle);

  persist = kafka_source_persist_new(driver);
  cr_assert(kafka_source_persist_init(persist, state, "topic", 0, RD_KAFKA_OFFSET_STORED, FALSE));
  cr_assert_eq(_persist_entry_version(state, persist_name), 1);

  g_free(persist_name);
  kafka_source_persist_unref(persist);
  log_pipe_unref(&driver->super.super.super.super);
  cancel_and_destroy_persist_state(state);
}

/* Two kafka() sources reading the same partition must not share a bookmark. */
Test(kafka_source, persist_entries_are_kept_per_driver)
{
  const gchar *persist_file = "test_kafka_persist_per_driver.persist";

  unlink(persist_file);
  PersistState *state = persist_state_new(persist_file);
  cr_assert(persist_state_start(state));

  KafkaSourceDriver *driver_a = _new_driver("kafka.a");
  KafkaSourceDriver *driver_b = _new_driver("kafka.b");
  KafkaSourcePersist *persist_a = kafka_source_persist_new(driver_a);
  KafkaSourcePersist *persist_b = kafka_source_persist_new(driver_b);
  cr_assert(kafka_source_persist_init(persist_a, state, "topic", 0, RD_KAFKA_OFFSET_STORED, FALSE));
  cr_assert(kafka_source_persist_init(persist_b, state, "topic", 0, RD_KAFKA_OFFSET_STORED, FALSE));

  cr_assert(persist_state_entry_exists(state, "kafka.a.topic#0"));
  cr_assert(persist_state_entry_exists(state, "kafka.b.topic#0"));

  kafka_source_persist_unref(persist_a);
  kafka_source_persist_unref(persist_b);
  log_pipe_unref(&driver_a->super.super.super.super);
  log_pipe_unref(&driver_b->super.super.super.super);
  cancel_and_destroy_persist_state(state);
}

/* Up to 4.31 the bookmark was named "<topic>#<partition>": an upgraded source continues from it. */
Test(kafka_source, legacy_persist_entry_is_moved_to_the_driver_entry)
{
  const gchar *persist_file = "test_kafka_persist_legacy.persist";

  unlink(persist_file);
  PersistState *state = persist_state_new(persist_file);
  cr_assert(persist_state_start(state));

  KafkaSourceDriver *driver = _new_driver("kafka.test");
  KafkaSourcePersist *persist = kafka_source_persist_new(driver);
  cr_assert(kafka_source_persist_init(persist, state, "topic", 0, RD_KAFKA_OFFSET_STORED, TRUE));
  kafka_source_persist_track_offset(persist, 41);
  _ack_offset(persist, state, 41);
  kafka_source_persist_unref(persist);
  cr_assert(persist_state_rename_entry(state, "kafka.test.topic#0", "topic#0"));

  persist = kafka_source_persist_new(driver);
  cr_assert(kafka_source_persist_init(persist, state, "topic", 0, RD_KAFKA_OFFSET_STORED, TRUE));

  int64_t position;
  kafka_source_persist_load_position(persist, &position);
  cr_assert_eq(position, 41);

  kafka_source_persist_unref(persist);
  log_pipe_unref(&driver->super.super.super.super);
  cancel_and_destroy_persist_state(state);
}

/* Offset 102 is a transaction marker: the consumer never receives it, so it must not block the commit. */
Test(kafka_source, offset_tracker_commits_past_offsets_never_received)
{
  const gchar *persist_file = "test_kafka_offset_tracker_gap.persist";

  unlink(persist_file);
  PersistState *state = persist_state_new(persist_file);
  cr_assert(persist_state_start(state));

  KafkaSourceDriver *driver = _new_driver("kafka.test");
  KafkaSourcePersist *persist = kafka_source_persist_new(driver);
  cr_assert(kafka_source_persist_init(persist, state, "topic", 0, RD_KAFKA_OFFSET_STORED, TRUE));

  const int64_t received[] = { 100, 101, 103 };
  for (gsize i = 0; i < G_N_ELEMENTS(received); i++)
    kafka_source_persist_track_offset(persist, received[i]);
  for (gsize i = 0; i < G_N_ELEMENTS(received); i++)
    _ack_offset(persist, state, received[i]);

  int64_t position;
  kafka_source_persist_load_position(persist, &position);
  cr_assert_eq(position, 103);

  kafka_source_persist_unref(persist);
  log_pipe_unref(&driver->super.super.super.super);
  cancel_and_destroy_persist_state(state);
}

/* 101 is acked last, after 102..2147: the run then ends on the last bit of the 2048-bit window. */
Test(kafka_source, offset_tracker_run_to_window_edge_does_not_abort)
{
  const gchar *persist_file = "test_kafka_offset_tracker_edge.persist";
  const int64_t first = 100;
  const int64_t last = first + 2047;

  unlink(persist_file);
  PersistState *state = persist_state_new(persist_file);
  cr_assert(persist_state_start(state));

  KafkaSourceDriver *driver = _new_driver("kafka.test");
  KafkaSourcePersist *persist = kafka_source_persist_new(driver);
  cr_assert(kafka_source_persist_init(persist, state, "topic", 0, RD_KAFKA_OFFSET_STORED, TRUE));

  for (int64_t offset = first; offset <= last; offset++)
    kafka_source_persist_track_offset(persist, offset);

  _ack_offset(persist, state, first);
  for (int64_t offset = first + 2; offset <= last; offset++)
    _ack_offset(persist, state, offset);
  _ack_offset(persist, state, first + 1);

  int64_t position;
  kafka_source_persist_load_position(persist, &position);
  cr_assert_eq(position, last);

  kafka_source_persist_unref(persist);
  log_pipe_unref(&driver->super.super.super.super);
  cancel_and_destroy_persist_state(state);
}

/* 100 and 101 are still in flight when the consumer jumps to 1101: the gap 102..1100
 * starts and ends inside a bitmap byte, with whole bytes in between. */
Test(kafka_source, offset_tracker_marks_a_long_gap_while_offsets_are_in_flight)
{
  const gchar *persist_file = "test_kafka_offset_tracker_long_gap.persist";

  unlink(persist_file);
  PersistState *state = persist_state_new(persist_file);
  cr_assert(persist_state_start(state));

  KafkaSourceDriver *driver = _new_driver("kafka.test");
  KafkaSourcePersist *persist = kafka_source_persist_new(driver);
  cr_assert(kafka_source_persist_init(persist, state, "topic", 0, RD_KAFKA_OFFSET_STORED, TRUE));

  kafka_source_persist_track_offset(persist, 100);
  kafka_source_persist_track_offset(persist, 101);
  kafka_source_persist_track_offset(persist, 1101);
  _ack_offset(persist, state, 1101);
  _ack_offset(persist, state, 100);
  _ack_offset(persist, state, 101);

  int64_t position;
  kafka_source_persist_load_position(persist, &position);
  cr_assert_eq(position, 1101);

  kafka_source_persist_unref(persist);
  log_pipe_unref(&driver->super.super.super.super);
  cancel_and_destroy_persist_state(state);
}

/* Everything is acked when the consumer jumps a million offsets ahead (e.g. retention removed them). */
Test(kafka_source, offset_tracker_jump_with_nothing_in_flight)
{
  const gchar *persist_file = "test_kafka_offset_tracker_jump.persist";
  const int64_t jump_to = 100 + 1000000;

  unlink(persist_file);
  PersistState *state = persist_state_new(persist_file);
  cr_assert(persist_state_start(state));

  KafkaSourceDriver *driver = _new_driver("kafka.test");
  KafkaSourcePersist *persist = kafka_source_persist_new(driver);
  cr_assert(kafka_source_persist_init(persist, state, "topic", 0, RD_KAFKA_OFFSET_STORED, TRUE));

  kafka_source_persist_track_offset(persist, 100);
  _ack_offset(persist, state, 100);
  kafka_source_persist_track_offset(persist, jump_to);
  kafka_source_persist_track_offset(persist, jump_to + 1);
  _ack_offset(persist, state, jump_to + 1);
  _ack_offset(persist, state, jump_to);

  int64_t position;
  kafka_source_persist_load_position(persist, &position);
  cr_assert_eq(position, jump_to + 1);

  kafka_source_persist_unref(persist);
  log_pipe_unref(&driver->super.super.super.super);
  cancel_and_destroy_persist_state(state);
}

/* The consumer reads the partition again from a lower offset, with a gap
 * (e.g. the topic was recreated): the gap is below the window, nothing to mark. */
Test(kafka_source, offset_tracker_gap_below_the_window)
{
  const gchar *persist_file = "test_kafka_offset_tracker_gap_below.persist";

  unlink(persist_file);
  PersistState *state = persist_state_new(persist_file);
  cr_assert(persist_state_start(state));

  KafkaSourceDriver *driver = _new_driver("kafka.test");
  KafkaSourcePersist *persist = kafka_source_persist_new(driver);
  cr_assert(kafka_source_persist_init(persist, state, "topic", 0, RD_KAFKA_OFFSET_STORED, TRUE));

  for (int64_t o = 0; o <= 5000; o++)
    {
      kafka_source_persist_track_offset(persist, o);
      _ack_offset(persist, state, o);
    }
  kafka_source_persist_track_offset(persist, 0);
  kafka_source_persist_track_offset(persist, 1);
  kafka_source_persist_track_offset(persist, 3);

  kafka_source_persist_unref(persist);
  log_pipe_unref(&driver->super.super.super.super);
  cancel_and_destroy_persist_state(state);
}

/* An ack 2048 offsets ahead doubles the window to 4096 bits, so the shift
 * that follows moves 384 bytes by 128: source and destination overlap. */
Test(kafka_source, offset_tracker_shift_after_window_growth_keeps_tracked_offsets)
{
  const gchar *persist_file = "test_kafka_offset_tracker.persist";
  const int64_t first = 100;

  unlink(persist_file);
  PersistState *state = persist_state_new(persist_file);
  cr_assert(persist_state_start(state));

  KafkaSourceDriver *driver = _new_driver("kafka.test");
  KafkaSourcePersist *persist = kafka_source_persist_new(driver);
  cr_assert(kafka_source_persist_init(persist, state, "topic", 0, RD_KAFKA_OFFSET_STORED, TRUE));

  for (int64_t offset = first; offset <= first + 2048; offset++)
    kafka_source_persist_track_offset(persist, offset);

  _ack_offset(persist, state, first);
  _ack_offset(persist, state, first + 2048);
  for (int64_t offset = first + 1; offset < first + 2048; offset++)
    _ack_offset(persist, state, offset);

  int64_t position;
  kafka_source_persist_load_position(persist, &position);
  cr_assert_eq(position, first + 2048);

  kafka_source_persist_unref(persist);
  log_pipe_unref(&driver->super.super.super.super);
  cancel_and_destroy_persist_state(state);
}

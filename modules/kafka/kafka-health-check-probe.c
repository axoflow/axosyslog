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

#include "kafka-health-check-probe.h"
#include "kafka-dest-driver.h"
#include "kafka-internal.h"
#include "endpoint/endpoint-threaded-probe.h"

#include <librdkafka/rdkafka.h>

typedef struct _KafkaMetadataProbe
{
  LogDestEndpointThreadedProbe super;
  /* a client of its own, without callbacks pointing to the destination,
   * as the thread of the probe may outlive it */
  rd_kafka_t *client;
} KafkaMetadataProbe;

/* runs in the thread of the probe */
static gboolean
_run(LogDestEndpointThreadedProbe *s, gint timeout, gchar **error)
{
  KafkaMetadataProbe *self = (KafkaMetadataProbe *) s;
  const struct rd_kafka_metadata *metadata = NULL;

  rd_kafka_resp_err_t err = rd_kafka_metadata(self->client, 0, NULL, &metadata, timeout * 1000);
  if (err != RD_KAFKA_RESP_ERR_NO_ERROR)
    {
      *error = g_strdup(rd_kafka_err2str(err));
      return FALSE;
    }

  rd_kafka_metadata_destroy(metadata);
  return TRUE;
}

static void
_destroy(LogDestEndpointThreadedProbe *s)
{
  KafkaMetadataProbe *self = (KafkaMetadataProbe *) s;

  rd_kafka_destroy(self->client);
}

static rd_kafka_t *
_construct_client(KafkaDestDriver *driver, GError **error)
{
  rd_kafka_conf_t *conf = rd_kafka_conf_new();
  gchar errbuf[1024];

  static gchar *protected_properties[] =
  {
    "bootstrap.servers",
    "metadata.broker.list",
  };
  if (!kafka_conf_set_prop(conf, "metadata.broker.list", driver->options.super.bootstrap_servers) ||
      !kafka_apply_config_props(conf, driver->options.super.config, protected_properties,
                                G_N_ELEMENTS(protected_properties)))
    {
      rd_kafka_conf_destroy(conf);
      g_set_error(error, LOG_DEST_ENDPOINT_PROBE_ERROR, 0, "the kafka client of the probe cannot be configured");
      return NULL;
    }
  rd_kafka_conf_set_log_cb(conf, NULL);

  rd_kafka_t *client = rd_kafka_new(RD_KAFKA_PRODUCER, conf, errbuf, sizeof(errbuf));
  if (!client)
    {
      rd_kafka_conf_destroy(conf);
      g_set_error(error, LOG_DEST_ENDPOINT_PROBE_ERROR, 0, "the kafka client of the probe cannot be created: %s",
                  errbuf);
      return NULL;
    }
  return client;
}

/* only kafka() creates these options, so the driver is a kafka() one */
static LogDestEndpointProbe *
_new_probe(LogDestEndpointProbeOptions *s, LogDestDriver *driver, LogDestEndpoint *endpoint, GError **error)
{
  rd_kafka_t *client = _construct_client((KafkaDestDriver *) driver, error);
  if (!client)
    return NULL;

  KafkaMetadataProbe *self = g_new0(KafkaMetadataProbe, 1);
  log_dest_endpoint_threaded_probe_init_instance(&self->super, endpoint);
  self->super.run = _run;
  self->super.destroy = _destroy;
  self->client = client;
  log_dest_endpoint_threaded_probe_start_thread(&self->super);
  return &self->super.super;
}

LogDestEndpointProbeOptions *
kafka_dd_new_default_probe_options(LogDestDriver *s)
{
  LogDestEndpointProbeOptions *self = g_new0(LogDestEndpointProbeOptions, 1);

  log_dest_endpoint_probe_options_init_instance(self, "kafka-metadata");
  self->new_probe = _new_probe;
  return self;
}

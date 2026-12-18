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

#include "grpc-health-probe.h"
#include "grpc-dest.hpp"

#include "compat/cpp-start.h"
#include "endpoint/endpoint-threaded-probe.h"
#include "mainloop.h"
#include "compat/cpp-end.h"

#include <grpcpp/grpcpp.h>
#include <grpcpp/impl/client_unary_call.h>
#include <grpcpp/impl/rpc_method.h>
#include <grpcpp/support/byte_buffer.h>

#include <chrono>
#include <string>
#include <vector>

#define GRPC_HEALTH_PROBE_NAME "grpc-health"

static const char *HEALTH_CHECK_METHOD = "/grpc.health.v1.Health/Check";

/* grpc.health.v1.HealthCheckResponse.ServingStatus */
enum
{
  SERVING_STATUS_UNKNOWN = 0,
  SERVING_STATUS_SERVING = 1,
  SERVING_STATUS_NOT_SERVING = 2,
  SERVING_STATUS_SERVICE_UNKNOWN = 3,
};

namespace {

/* The health messages are encoded by hand, there is no generated code for
 * them:
 *
 *   message HealthCheckRequest { string service = 1; }
 *   message HealthCheckResponse { ServingStatus status = 1; }
 */
void
append_varint(std::string &out, guint64 value)
{
  while (value >= 0x80)
    {
      out.push_back((char)((value & 0x7f) | 0x80));
      value >>= 7;
    }
  out.push_back((char) value);
}

bool
read_varint(const std::string &in, size_t &pos, guint64 &value)
{
  value = 0;
  for (int shift = 0; shift < 64 && pos < in.size(); shift += 7)
    {
      guint8 byte = (guint8) in[pos++];
      value |= (guint64)(byte & 0x7f) << shift;
      if (!(byte & 0x80))
        return true;
    }
  return false;
}

std::string
encode_request(const std::string &service)
{
  std::string request;

  if (service.empty())
    return request;

  request.push_back(0x0a);
  append_varint(request, service.size());
  request.append(service);
  return request;
}

bool
decode_serving_status(const std::string &response, guint64 &status)
{
  size_t pos = 0;

  status = SERVING_STATUS_UNKNOWN;
  while (pos < response.size())
    {
      guint64 key, value;
      if (!read_varint(response, pos, key))
        return false;

      switch (key & 0x7)
        {
        case 0:
          if (!read_varint(response, pos, value))
            return false;
          if ((key >> 3) == 1)
            status = value;
          break;
        case 1:
          pos += 8;
          break;
        case 2:
          if (!read_varint(response, pos, value))
            return false;
          pos += value;
          break;
        case 5:
          pos += 4;
          break;
        default:
          return false;
        }
    }
  return pos == response.size();
}

const char *
serving_status_to_str(guint64 status)
{
  switch (status)
    {
    case SERVING_STATUS_SERVING:
      return "SERVING";
    case SERVING_STATUS_NOT_SERVING:
      return "NOT_SERVING";
    case SERVING_STATUS_SERVICE_UNKNOWN:
      return "SERVICE_UNKNOWN";
    default:
      return "UNKNOWN";
    }
}

class HealthClient
{
public:
  HealthClient(std::shared_ptr<::grpc::Channel> channel_, const std::string &service)
    : channel(channel_),
      method(HEALTH_CHECK_METHOD, ::grpc::internal::RpcMethod::NORMAL_RPC, channel_),
      request(encode_request(service))
  {
  }

  /* blocks, runs in the thread of the probe */
  bool check(int timeout, std::string &error)
  {
    ::grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(timeout));
    /* do not fail right away while the channel is backing off after a
     * failure, the server may be back already, the deadline still applies */
    context.set_wait_for_ready(true);

    ::grpc::Slice slice(this->request);
    ::grpc::ByteBuffer request_buffer(&slice, 1);
    ::grpc::ByteBuffer response_buffer;

    ::grpc::Status status = ::grpc::internal::BlockingUnaryCall(this->channel.get(), this->method, &context,
                                                                request_buffer, &response_buffer);

    /* the server answered, it just has no health service */
    if (status.error_code() == ::grpc::StatusCode::UNIMPLEMENTED)
      return true;

    if (!status.ok())
      {
        error = "gRPC error " + std::to_string(status.error_code()) + ": " + status.error_message();
        return false;
      }

    std::vector<::grpc::Slice> slices;
    response_buffer.Dump(&slices);
    std::string response;
    for (auto &s : slices)
      response.append((const char *) s.begin(), s.size());

    guint64 serving_status;
    if (!decode_serving_status(response, serving_status))
      {
        error = "invalid health check response";
        return false;
      }
    if (serving_status != SERVING_STATUS_SERVING)
      {
        error = std::string("health status ") + serving_status_to_str(serving_status);
        return false;
      }
    return true;
  }

private:
  std::shared_ptr<::grpc::Channel> channel;
  const ::grpc::internal::RpcMethod method;
  std::string request;
};

}

/* the probe, gRPC blocks, so it runs in a thread of its own */

typedef struct _GrpcHealthProbe
{
  LogDestEndpointThreadedProbe super;
  HealthClient *client;
} GrpcHealthProbe;

static gboolean
_run(LogDestEndpointThreadedProbe *s, gint timeout, gchar **error)
{
  GrpcHealthProbe *self = (GrpcHealthProbe *) s;
  std::string error_message;

  if (self->client->check(timeout, error_message))
    return TRUE;

  *error = g_strdup(error_message.c_str());
  return FALSE;
}

static void
_destroy(LogDestEndpointThreadedProbe *s)
{
  GrpcHealthProbe *self = (GrpcHealthProbe *) s;

  delete self->client;
}

/* options */

typedef struct _GrpcHealthProbeOptions
{
  LogDestEndpointProbeOptions super;
  gchar *service;
} GrpcHealthProbeOptions;

void
grpc_health_probe_options_set_service(LogDestEndpointProbeOptions *s, const gchar *service)
{
  GrpcHealthProbeOptions *self = (GrpcHealthProbeOptions *) s;

  g_free(self->service);
  self->service = g_strdup(service);
}

static void
_format_options(LogDestEndpointProbeOptions *s, GString *result)
{
  GrpcHealthProbeOptions *self = (GrpcHealthProbeOptions *) s;

  if (self->service)
    g_string_append_printf(result, "%s(service(\"%s\"))", s->name, self->service);
  else
    g_string_append_printf(result, "%s()", s->name);
}

static void
_free_options(LogDestEndpointProbeOptions *s)
{
  GrpcHealthProbeOptions *self = (GrpcHealthProbeOptions *) s;

  g_free(self->service);
}

/* the options supplied by the driver itself: the driver is known to be a gRPC destination */
static LogDestEndpointProbe *
_new_probe_of_driver(LogDestEndpointProbeOptions *s, LogDestDriver *driver, LogDestEndpoint *endpoint, GError **error)
{
  GrpcHealthProbeOptions *options = (GrpcHealthProbeOptions *) s;
  GrpcDestDriver *grpc_driver = (GrpcDestDriver *) driver;

  main_loop_assert_main_thread();

  std::shared_ptr<::grpc::Channel> channel = grpc_driver->cpp->create_channel();
  if (!channel)
    {
      g_set_error(error, LOG_DEST_ENDPOINT_PROBE_ERROR, 0, "grpc-health() cannot create its gRPC channel");
      return NULL;
    }

  GrpcHealthProbe *self = g_new0(GrpcHealthProbe, 1);
  log_dest_endpoint_threaded_probe_init_instance(&self->super, endpoint);
  self->super.run = _run;
  self->super.destroy = _destroy;
  self->client = new HealthClient(channel, options->service ? : "");
  log_dest_endpoint_threaded_probe_start_thread(&self->super);
  return &self->super.super;
}

/* The options parsed from the configuration.  Every gRPC module has a copy
 * of this code, so the probe is created by the module of the driver: using
 * the probe options the driver supplies. */
static LogDestEndpointProbe *
_new_probe(LogDestEndpointProbeOptions *s, LogDestDriver *driver, LogDestEndpoint *endpoint, GError **error)
{
  GrpcHealthProbeOptions *self = (GrpcHealthProbeOptions *) s;
  LogDestEndpointProbeOptions *driver_options = log_dest_driver_new_default_probe_options(driver);

  if (!driver_options || strcmp(driver_options->name, GRPC_HEALTH_PROBE_NAME) != 0)
    {
      log_dest_endpoint_probe_options_free(driver_options);
      g_set_error(error, LOG_DEST_ENDPOINT_PROBE_ERROR, 0, "grpc-health() works only in gRPC based destinations");
      return NULL;
    }

  if (self->service)
    grpc_health_probe_options_set_service(driver_options, self->service);
  LogDestEndpointProbe *probe = log_dest_endpoint_probe_options_new_probe(driver_options, driver, endpoint, error);
  log_dest_endpoint_probe_options_free(driver_options);
  return probe;
}

static GrpcHealthProbeOptions *
_options_new(void)
{
  GrpcHealthProbeOptions *self = g_new0(GrpcHealthProbeOptions, 1);

  log_dest_endpoint_probe_options_init_instance(&self->super, GRPC_HEALTH_PROBE_NAME);
  self->super.format = _format_options;
  self->super.free_fn = _free_options;
  return self;
}

LogDestEndpointProbeOptions *
grpc_health_probe_options_new(void)
{
  GrpcHealthProbeOptions *self = _options_new();

  self->super.new_probe = _new_probe;
  return &self->super;
}

LogDestEndpointProbeOptions *
grpc_dd_new_default_probe_options(LogDestDriver *s)
{
  GrpcHealthProbeOptions *self = _options_new();

  self->super.new_probe = _new_probe_of_driver;
  return &self->super;
}

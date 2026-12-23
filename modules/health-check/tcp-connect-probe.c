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

#include "tcp-connect-probe.h"
#include "endpoint/endpoint-threaded-probe.h"
#include "fdhelpers.h"

#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>

/* resolving and connecting may block, so the probe runs in a thread of
 * its own, see endpoint/endpoint-threaded-probe.h */
typedef struct _TcpConnectProbe
{
  LogDestEndpointThreadedProbe super;
  /* copied, the thread may outlive the endpoint */
  gchar *host;
  gchar *port;
} TcpConnectProbe;

/* "host:port", "[ipv6]:port" */
static gboolean
_split_host_port(const gchar *address, gchar **host, guint16 *port)
{
  const gchar *port_sep;

  if (address[0] == '[')
    {
      const gchar *host_end = strchr(address, ']');
      if (!host_end || host_end[1] != ':')
        return FALSE;
      *host = g_strndup(address + 1, host_end - address - 1);
      port_sep = host_end + 1;
    }
  else
    {
      port_sep = strrchr(address, ':');
      if (!port_sep || port_sep == address)
        return FALSE;
      *host = g_strndup(address, port_sep - address);
    }

  gchar *end;
  gulong value = strtoul(port_sep + 1, &end, 10);
  if (*end || value == 0 || value > G_MAXUINT16)
    {
      g_free(*host);
      return FALSE;
    }
  *port = (guint16) value;
  return TRUE;
}

static gboolean
_is_datagram_transport(const gchar *transport)
{
  return g_str_has_prefix(transport, "udp") || strcmp(transport, "dtls") == 0
         || strcmp(transport, "unix-dgram") == 0;
}

gboolean
tcp_connect_probe_is_applicable(LogDestEndpoint *endpoint)
{
  gchar *host;
  guint16 port;

  if (_is_datagram_transport(endpoint->transport))
    return FALSE;
  if (!_split_host_port(endpoint->address, &host, &port))
    return FALSE;
  g_free(host);
  return TRUE;
}

static gint64
_remaining_msec(gint64 deadline)
{
  gint64 remaining = (deadline - g_get_monotonic_time()) / 1000;
  return remaining > 0 ? remaining : 0;
}

/* returns 0 on success, an errno value otherwise */
static gint
_connect_with_deadline(struct addrinfo *ai, gint64 deadline)
{
  gint fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
  if (fd < 0)
    return errno;

  /* no SOCK_CLOEXEC on macOS */
  g_fd_set_cloexec(fd, TRUE);
  g_fd_set_nonblock(fd, TRUE);

  gint error = 0;
  if (connect(fd, ai->ai_addr, ai->ai_addrlen) < 0)
    {
      error = errno;
      if (error == EINPROGRESS)
        {
          struct pollfd pfd = { .fd = fd, .events = POLLOUT };
          gint rc = poll(&pfd, 1, (gint) _remaining_msec(deadline));

          if (rc == 0)
            error = ETIMEDOUT;
          else if (rc < 0)
            error = errno;
          else
            {
              socklen_t error_len = sizeof(error);
              if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &error_len) < 0)
                error = errno;
            }
        }
    }
  close(fd);
  return error;
}

/* runs in the thread of the probe */
static gboolean
_run(LogDestEndpointThreadedProbe *s, gint timeout, gchar **error)
{
  TcpConnectProbe *self = (TcpConnectProbe *) s;
  gint64 deadline = g_get_monotonic_time() + (gint64) timeout * G_USEC_PER_SEC;
  struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM };
  struct addrinfo *addresses = NULL;

  gint rc = getaddrinfo(self->host, self->port, &hints, &addresses);
  if (rc != 0)
    {
      *error = g_strdup_printf("cannot resolve the address of the endpoint: %s", gai_strerror(rc));
      return FALSE;
    }

  /* any of the addresses accepting a connection will do */
  gint last_error = ETIMEDOUT;
  for (struct addrinfo *ai = addresses; ai && _remaining_msec(deadline) > 0; ai = ai->ai_next)
    {
      last_error = _connect_with_deadline(ai, deadline);
      if (last_error == 0)
        break;
    }
  freeaddrinfo(addresses);

  if (last_error != 0)
    {
      *error = g_strdup(g_strerror(last_error));
      return FALSE;
    }
  return TRUE;
}

static void
_destroy(LogDestEndpointThreadedProbe *s)
{
  TcpConnectProbe *self = (TcpConnectProbe *) s;

  g_free(self->host);
  g_free(self->port);
}

static LogDestEndpointProbe *
_new_probe(LogDestEndpointProbeOptions *s, struct _LogDestDriver *driver, LogDestEndpoint *endpoint,
           GError **error)
{
  gchar *host;
  guint16 port;

  if (_is_datagram_transport(endpoint->transport) || !_split_host_port(endpoint->address, &host, &port))
    {
      g_set_error(error, LOG_DEST_ENDPOINT_PROBE_ERROR, 0,
                  "tcp-connect() needs a TCP endpoint with a host and a port, not %s",
                  log_dest_endpoint_get_key(endpoint));
      return NULL;
    }

  TcpConnectProbe *self = g_new0(TcpConnectProbe, 1);
  log_dest_endpoint_threaded_probe_init_instance(&self->super, endpoint);
  self->super.run = _run;
  self->super.destroy = _destroy;
  self->host = host;
  self->port = g_strdup_printf("%u", port);
  log_dest_endpoint_threaded_probe_start_thread(&self->super);
  return &self->super.super;
}

LogDestEndpointProbeOptions *
tcp_connect_probe_options_new(void)
{
  LogDestEndpointProbeOptions *self = g_new0(LogDestEndpointProbeOptions, 1);

  log_dest_endpoint_probe_options_init_instance(self, "tcp-connect");
  self->new_probe = _new_probe;
  return self;
}

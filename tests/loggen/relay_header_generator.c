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
#include "relay_header_generator.h"
#include "loggen_helper.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TRANSPORT_NAME_LEN 32

/* The wire format of transport(relay), documented in lib/logproto/relay-header.h.
 * Everything is in network byte order. */
struct relay_hdr
{
  uint8_t magic[3];       /* hex F5 41 58 */
  uint8_t version;
  uint16_t header_len;    /* with the addresses and the values */
  uint8_t address_family; /* 4 or 6 */
  uint8_t ip_protocol;
  uint32_t message_len;
  uint32_t flags;
  uint64_t recvd_usec;    /* since the epoch */
};

struct relay_ipv4_addrs
{
  struct in_addr src_addr;
  struct in_addr dst_addr;
  uint16_t src_port;
  uint16_t dst_port;
};

struct relay_ipv6_addrs
{
  struct in6_addr src_addr;
  struct in6_addr dst_addr;
  uint16_t src_port;
  uint16_t dst_port;
};

struct relay_value
{
  uint16_t type;          /* 1: $TRANSPORT */
  uint16_t len;
};

G_STATIC_ASSERT(sizeof(struct relay_hdr) == 24);
G_STATIC_ASSERT(sizeof(struct relay_ipv4_addrs) == 12);
G_STATIC_ASSERT(sizeof(struct relay_ipv6_addrs) == 36);
G_STATIC_ASSERT(sizeof(struct relay_value) == 4);

typedef struct _RelayHeader
{
  struct relay_hdr fixed;
  /* the addresses and $TRANSPORT */
  guchar variable[sizeof(struct relay_ipv6_addrs) + sizeof(struct relay_value) + MAX_TRANSPORT_NAME_LEN];
  int variable_len;
} RelayHeader;

/* the header of each connection, apart from what is specific to the message */
static RelayHeader *relay_headers;

static void
append(RelayHeader *self, gconstpointer data, gsize len)
{
  g_assert(self->variable_len + len <= sizeof(self->variable));
  memcpy(self->variable + self->variable_len, data, len);
  self->variable_len += len;
}

static gboolean
append_addresses(RelayHeader *self, const char *src_ip, in_port_t src_port, const char *dst_ip, in_port_t dst_port)
{
  struct relay_ipv4_addrs ipv4 = { .src_port = src_port, .dst_port = dst_port };
  struct relay_ipv6_addrs ipv6 = { .src_port = src_port, .dst_port = dst_port };

  if (inet_pton(AF_INET, src_ip, &ipv4.src_addr) == 1 && inet_pton(AF_INET, dst_ip, &ipv4.dst_addr) == 1)
    {
      self->fixed.address_family = 4;
      append(self, &ipv4, sizeof(ipv4));
      return TRUE;
    }

  if (inet_pton(AF_INET6, src_ip, &ipv6.src_addr) == 1 && inet_pton(AF_INET6, dst_ip, &ipv6.dst_addr) == 1)
    {
      self->fixed.address_family = 6;
      append(self, &ipv6, sizeof(ipv6));
      return TRUE;
    }

  ERROR("the source and destination of the relay header must be two IPv4 or two IPv6 addresses (%s, %s)\n",
        src_ip, dst_ip);
  return FALSE;
}

static void
append_transport_name(RelayHeader *self, const char *transport_name)
{
  gsize len = strlen(transport_name);
  struct relay_value value = { .type = htons(1), .len = htons(len) };

  append(self, &value, sizeof(value));
  append(self, transport_name, len);
}

static gboolean
parse_port(const char *port, int default_port, in_port_t *result)
{
  if (!port)
    {
      *result = htons(default_port);
      return TRUE;
    }

  char *end;
  long value = strtol(port, &end, 10);
  if (end == port || *end || value < 0 || value > G_MAXUINT16)
    {
      ERROR("invalid port for the relay header (%s)\n", port);
      return FALSE;
    }

  *result = htons(value);
  return TRUE;
}

static gboolean
init_relay_header(RelayHeader *self, int connection, const char *transport_name,
                  const char *src_ip, const char *src_port, const char *dst_ip, const char *dst_port)
{
  char default_src_ip[INET_ADDRSTRLEN];
  in_port_t src_port_be, dst_port_be;

  if (!src_ip)
    {
      g_snprintf(default_src_ip, sizeof(default_src_ip), "192.168.1.%d", 1 + connection % 254);
      src_ip = default_src_ip;
    }
  if (!dst_ip)
    dst_ip = strchr(src_ip, ':') ? "fd00::1" : "192.168.0.1";

  if (!parse_port(src_port, 10000 + connection % 50000, &src_port_be) || !parse_port(dst_port, 514, &dst_port_be))
    return FALSE;

  memcpy(self->fixed.magic, "\xF5\x41\x58", 3);
  self->fixed.version = 1;
  self->fixed.ip_protocol = IPPROTO_TCP;
  if (!append_addresses(self, src_ip, src_port_be, dst_ip, dst_port_be))
    return FALSE;
  append_transport_name(self, transport_name);
  self->fixed.header_len = htons(sizeof(self->fixed) + self->variable_len);
  return TRUE;
}

gboolean
init_relay_headers(int nr_connections, const char *transport_name,
                   const char *src_ip, const char *src_port, const char *dst_ip, const char *dst_port)
{
  relay_headers = g_new0(RelayHeader, nr_connections);
  for (int i = 0; i < nr_connections; i++)
    {
      if (!init_relay_header(&relay_headers[i], i, transport_name, src_ip, src_port, dst_ip, dst_port))
        {
          free_relay_headers();
          return FALSE;
        }
    }
  return TRUE;
}

void
free_relay_headers(void)
{
  g_free(relay_headers);
  relay_headers = NULL;
}

int
get_relay_header_len(int connection)
{
  return sizeof(relay_headers[connection].fixed) + relay_headers[connection].variable_len;
}

void
generate_relay_header(char *buffer, int connection, int message_len)
{
  const RelayHeader *self = &relay_headers[connection];
  struct relay_hdr fixed = self->fixed;

  fixed.message_len = htonl(message_len);
  fixed.recvd_usec = GUINT64_TO_BE((guint64) g_get_real_time());
  memcpy(buffer, &fixed, sizeof(fixed));
  memcpy(buffer + sizeof(fixed), self->variable, self->variable_len);
}

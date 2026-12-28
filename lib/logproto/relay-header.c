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
#include "logproto/relay-header.h"
#include "messages.h"
#include "str-format.h"

#include <string.h>

#define RELAY_HEADER_MAGIC 0xF5, 'A', 'X'
#define RELAY_HEADER_VERSION 1

typedef struct _RelayHeaderFixedPart
{
  guint8 magic[3];
  guint8 version;
  guint16 header_len;
  guint8 address_family;
  guint8 ip_protocol;
  guint32 message_len;
  guint32 flags;
  guint64 recvd_usec;
} RelayHeaderFixedPart;

typedef struct _RelayHeaderIPv4Addresses
{
  struct in_addr src_addr;
  struct in_addr dst_addr;
  guint16 src_port;
  guint16 dst_port;
} RelayHeaderIPv4Addresses;

typedef struct _RelayHeaderIPv6Addresses
{
  struct in6_addr src_addr;
  struct in6_addr dst_addr;
  guint16 src_port;
  guint16 dst_port;
} RelayHeaderIPv6Addresses;

typedef struct _RelayHeaderTLV
{
  guint16 type;
  guint16 len;
} RelayHeaderTLV;

typedef struct _RelayHeaderSequence
{
  guint64 stream_id;
  guint64 number;
} RelayHeaderSequence;

typedef struct _RelayHeaderRcptid
{
  guint32 host_id;
  guint32 rcptid_high;
  guint32 rcptid_low;
} RelayHeaderRcptid;

typedef struct _RelayHeaderContinuation
{
  guint32 previous_connection_id;
  guint32 original_connection_id;
  guint64 first_number;
} RelayHeaderContinuation;

/* these are copied to/from the wire as is */
G_STATIC_ASSERT(sizeof(RelayHeaderFixedPart) == 24);
G_STATIC_ASSERT(sizeof(RelayHeaderIPv4Addresses) == 12);
G_STATIC_ASSERT(sizeof(RelayHeaderIPv6Addresses) == 36);
G_STATIC_ASSERT(sizeof(RelayHeaderTLV) == 4);
G_STATIC_ASSERT(sizeof(RelayHeaderSequence) == 16);
G_STATIC_ASSERT(sizeof(RelayHeaderContinuation) == 16);
G_STATIC_ASSERT(sizeof(RelayHeaderRcptid) == 12);
G_STATIC_ASSERT(RELAY_HEADER_MAX_LEN <= G_MAXUINT16);

enum
{
  RHAF_UNKNOWN = 0,
  RHAF_INET = 4,
  RHAF_INET6 = 6,
};

/* part of the wire format, just like the types below */
enum
{
  RHF_HEARTBEAT = 0x0001,
};

/* The types are part of the wire format, never change or reuse them */
enum
{
  RHT_TRANSPORT = 1,
  RHT_TLS_X509_CN = 2,
  RHT_TLS_X509_O = 3,
  RHT_TLS_X509_OU = 4,
  RHT_TLS_X509_FP = 5,
  RHT_SEQUENCE = 6,
  RHT_CONTINUATION = 7,
  RHT_RCPTID = 8,
};

/* name-value pairs transferred as a TLV */
static struct
{
  guint16 type;
  const gchar *name;
  NVHandle handle;
} relayed_values[] =
{
  { RHT_TRANSPORT, "TRANSPORT" },
  { RHT_TLS_X509_CN, ".tls.x509_cn" },
  { RHT_TLS_X509_O, ".tls.x509_o" },
  { RHT_TLS_X509_OU, ".tls.x509_ou" },
  { RHT_TLS_X509_FP, ".tls.x509_fp" },
};

/* the ones that the receiver adds based on the sequence */
static struct
{
  NVHandle stream_id;
  NVHandle seqnum;
} handles;

static inline guchar *
_append(guchar *pos, gconstpointer data, gsize len)
{
  memcpy(pos, data, len);
  return pos + len;
}

static guchar *
_format_ipv4_addresses(const LogMessage *msg, guchar *pos)
{
  RelayHeaderIPv4Addresses addresses = {0};
  struct sockaddr_in *src = g_sockaddr_inet_get_sa(msg->saddr);

  addresses.src_addr = src->sin_addr;
  addresses.src_port = src->sin_port;
  if (msg->daddr && g_sockaddr_inet_check(msg->daddr))
    {
      struct sockaddr_in *dst = g_sockaddr_inet_get_sa(msg->daddr);

      addresses.dst_addr = dst->sin_addr;
      addresses.dst_port = dst->sin_port;
    }
  return _append(pos, &addresses, sizeof(addresses));
}

#if SYSLOG_NG_ENABLE_IPV6
static guchar *
_format_ipv6_addresses(const LogMessage *msg, guchar *pos)
{
  RelayHeaderIPv6Addresses addresses = {0};
  struct sockaddr_in6 *src = g_sockaddr_inet6_get_sa(msg->saddr);

  addresses.src_addr = src->sin6_addr;
  addresses.src_port = src->sin6_port;
  if (msg->daddr && g_sockaddr_inet6_check(msg->daddr))
    {
      struct sockaddr_in6 *dst = g_sockaddr_inet6_get_sa(msg->daddr);

      addresses.dst_addr = dst->sin6_addr;
      addresses.dst_port = dst->sin6_port;
    }
  return _append(pos, &addresses, sizeof(addresses));
}
#endif

static guchar *
_format_addresses(const LogMessage *msg, guint8 *address_family, guchar *pos)
{
  *address_family = RHAF_UNKNOWN;
  if (!msg->saddr)
    return pos;

  if (g_sockaddr_inet_check(msg->saddr))
    {
      *address_family = RHAF_INET;
      return _format_ipv4_addresses(msg, pos);
    }
#if SYSLOG_NG_ENABLE_IPV6
  if (g_sockaddr_inet6_check(msg->saddr))
    {
      *address_family = RHAF_INET6;
      return _format_ipv6_addresses(msg, pos);
    }
#endif
  return pos;
}

static guchar *
_format_continuation(const RelaySequence *sequence, guchar *pos)
{
  RelayHeaderContinuation value =
  {
    .previous_connection_id = GUINT32_TO_BE(sequence->previous_connection_id),
    .original_connection_id = GUINT32_TO_BE(sequence->original_connection_id),
    .first_number = GUINT64_TO_BE(sequence->first_number),
  };
  RelayHeaderTLV tlv =
  {
    .type = GUINT16_TO_BE(RHT_CONTINUATION),
    .len = GUINT16_TO_BE(sizeof(value)),
  };
  pos = _append(pos, &tlv, sizeof(tlv));
  return _append(pos, &value, sizeof(value));
}

static guchar *
_format_sequence(const RelaySequence *sequence, guchar *pos)
{
  if (sequence->stream_id == 0)
    return pos;

  RelayHeaderSequence value =
  {
    .stream_id = GUINT64_TO_BE(sequence->stream_id),
    .number = GUINT64_TO_BE(sequence->number),
  };
  RelayHeaderTLV tlv =
  {
    .type = GUINT16_TO_BE(RHT_SEQUENCE),
    .len = GUINT16_TO_BE(sizeof(value)),
  };
  pos = _append(pos, &tlv, sizeof(tlv));
  pos = _append(pos, &value, sizeof(value));
  return sequence->previous_connection_id ? _format_continuation(sequence, pos) : pos;
}

static guchar *
_format_rcptid(const LogMessage *msg, guchar *pos)
{
  if (msg->rcptid == 0)
    return pos;

  RelayHeaderRcptid value =
  {
    .host_id = GUINT32_TO_BE(msg->host_id),
    .rcptid_high = GUINT32_TO_BE((guint32) (msg->rcptid >> 32)),
    .rcptid_low = GUINT32_TO_BE((guint32) msg->rcptid),
  };
  RelayHeaderTLV tlv =
  {
    .type = GUINT16_TO_BE(RHT_RCPTID),
    .len = GUINT16_TO_BE(sizeof(value)),
  };
  pos = _append(pos, &tlv, sizeof(tlv));
  return _append(pos, &value, sizeof(value));
}

static guchar *
_format_values(const LogMessage *msg, guchar *pos, const guchar *end)
{
  for (gint i = 0; i < G_N_ELEMENTS(relayed_values); i++)
    {
      gssize value_len;
      const gchar *value = log_msg_get_value_if_set(msg, relayed_values[i].handle, &value_len);

      if (!value || value_len == 0)
        continue;

      if (sizeof(RelayHeaderTLV) + value_len > end - pos)
        {
          msg_warning_once("WARNING: a name-value pair does not fit into the header of transport(relay), "
                           "it won't be sent along with the message",
                           evt_tag_str("name", relayed_values[i].name),
                           evt_tag_long("length", value_len));
          continue;
        }

      RelayHeaderTLV tlv =
      {
        .type = GUINT16_TO_BE(relayed_values[i].type),
        .len = GUINT16_TO_BE(value_len),
      };
      pos = _append(pos, &tlv, sizeof(tlv));
      pos = _append(pos, value, value_len);
    }
  return pos;
}

static inline guint64
_get_recvd_usec(const LogMessage *msg)
{
  const UnixTime *recvd = &msg->timestamps[LM_TS_RECVD];

  if (recvd->ut_sec <= 0)
    return 0;
  return (guint64) recvd->ut_sec * G_USEC_PER_SEC + recvd->ut_usec;
}

gsize
relay_header_format(const LogMessage *msg, guint32 message_len, const RelaySequence *sequence, guchar *buf)
{
  RelayHeaderFixedPart fixed =
  {
    .magic = { RELAY_HEADER_MAGIC },
    .version = RELAY_HEADER_VERSION,
    .ip_protocol = msg->proto,
    .message_len = GUINT32_TO_BE(message_len),
    .recvd_usec = GUINT64_TO_BE(_get_recvd_usec(msg)),
  };
  guchar *pos = buf + sizeof(fixed);

  pos = _format_addresses(msg, &fixed.address_family, pos);
  pos = _format_sequence(sequence, pos);
  pos = _format_rcptid(msg, pos);
  pos = _format_values(msg, pos, buf + RELAY_HEADER_MAX_LEN);

  gsize header_len = pos - buf;
  fixed.header_len = GUINT16_TO_BE((guint16) header_len);
  memcpy(buf, &fixed, sizeof(fixed));
  return header_len;
}

gsize
relay_header_format_heartbeat(const RelaySequence *next, guchar *buf)
{
  guchar *end = _format_sequence(next, buf + sizeof(RelayHeaderFixedPart));
  RelayHeaderFixedPart fixed =
  {
    .magic = { RELAY_HEADER_MAGIC },
    .version = RELAY_HEADER_VERSION,
    .header_len = GUINT16_TO_BE((guint16) (end - buf)),
    .address_family = RHAF_UNKNOWN,
    .flags = GUINT32_TO_BE(RHF_HEARTBEAT),
    .recvd_usec = GUINT64_TO_BE(g_get_real_time()),
  };

  memcpy(buf, &fixed, sizeof(fixed));
  return end - buf;
}

void
relay_address_cache_clear(RelayAddressCache *self)
{
  g_clear_pointer(&self->src_addr, g_sockaddr_unref);
  g_clear_pointer(&self->dst_addr, g_sockaddr_unref);
}

static inline GSockAddr *
_replace_cached_addr(GSockAddr **cached, GSockAddr *addr)
{
  g_sockaddr_unref(*cached);
  *cached = addr;
  return g_sockaddr_ref(addr);
}

static GSockAddr *
_get_ipv4_addr(GSockAddr **cached, struct in_addr addr, guint16 port)
{
  if (*cached && g_sockaddr_inet_check(*cached))
    {
      struct sockaddr_in *sin = g_sockaddr_inet_get_sa(*cached);

      if (sin->sin_addr.s_addr == addr.s_addr && sin->sin_port == port)
        return g_sockaddr_ref(*cached);
    }

  struct sockaddr_in sin = { .sin_family = AF_INET, .sin_addr = addr, .sin_port = port };
  return _replace_cached_addr(cached, g_sockaddr_inet_new2(&sin));
}

static gsize
_parse_ipv4_addresses(const guchar *pos, gsize left, RelayAddressCache *cache, LogTransportAuxData *aux)
{
  RelayHeaderIPv4Addresses addresses;

  if (left < sizeof(addresses))
    return 0;
  memcpy(&addresses, pos, sizeof(addresses));

  log_transport_aux_data_set_peer_addr_ref(aux, _get_ipv4_addr(&cache->src_addr, addresses.src_addr,
                                           addresses.src_port));
  log_transport_aux_data_set_local_addr_ref(aux, _get_ipv4_addr(&cache->dst_addr, addresses.dst_addr,
                                            addresses.dst_port));
  return sizeof(addresses);
}

#if SYSLOG_NG_ENABLE_IPV6
static GSockAddr *
_get_ipv6_addr(GSockAddr **cached, const struct in6_addr *addr, guint16 port)
{
  if (*cached && g_sockaddr_inet6_check(*cached))
    {
      struct sockaddr_in6 *sin6 = g_sockaddr_inet6_get_sa(*cached);

      if (memcmp(&sin6->sin6_addr, addr, sizeof(*addr)) == 0 && sin6->sin6_port == port)
        return g_sockaddr_ref(*cached);
    }

  struct sockaddr_in6 sin6 = { .sin6_family = AF_INET6, .sin6_addr = *addr, .sin6_port = port };
  return _replace_cached_addr(cached, g_sockaddr_inet6_new2(&sin6));
}
#endif

static gsize
_parse_ipv6_addresses(const guchar *pos, gsize left, RelayAddressCache *cache, LogTransportAuxData *aux)
{
  RelayHeaderIPv6Addresses addresses;

  if (left < sizeof(addresses))
    return 0;
  memcpy(&addresses, pos, sizeof(addresses));

#if SYSLOG_NG_ENABLE_IPV6
  log_transport_aux_data_set_peer_addr_ref(aux, _get_ipv6_addr(&cache->src_addr, &addresses.src_addr,
                                           addresses.src_port));
  log_transport_aux_data_set_local_addr_ref(aux, _get_ipv6_addr(&cache->dst_addr, &addresses.dst_addr,
                                            addresses.dst_port));
#endif
  return sizeof(addresses);
}

static gboolean
_parse_addresses(guint8 address_family, const guchar **pos, const guchar *end, RelayAddressCache *cache,
                 LogTransportAuxData *aux)
{
  gsize consumed;

  switch (address_family)
    {
    case RHAF_UNKNOWN:
      return TRUE;
    case RHAF_INET:
      consumed = _parse_ipv4_addresses(*pos, end - *pos, cache, aux);
      break;
    case RHAF_INET6:
      consumed = _parse_ipv6_addresses(*pos, end - *pos, cache, aux);
      break;
    default:
      return FALSE;
    }
  *pos += consumed;
  return consumed > 0;
}

static void
_parse_value(guint16 type, const guchar *value, gsize value_len, LogTransportAuxData *aux)
{
  for (gint i = 0; i < G_N_ELEMENTS(relayed_values); i++)
    {
      if (relayed_values[i].type != type)
        continue;

      log_transport_aux_data_add_nv_pair(aux, relayed_values[i].handle, (const gchar *) value, value_len);
      return;
    }

  /* sent by a newer version, skip */
}

static void
_add_sequence(const RelaySequence *sequence, LogTransportAuxData *aux)
{
  gchar stream_id[32];
  gchar seqnum[32];
  gint len;

  len = format_uint64_into_padded_buffer(stream_id, sizeof(stream_id), 8, '0', 16, sequence->stream_id >> 32);
  stream_id[len++] = '@';
  len += format_uint64_into_padded_buffer(stream_id + len, sizeof(stream_id) - len, 8, '0', 16,
                                          (guint32) sequence->stream_id);
  log_transport_aux_data_add_nv_pair(aux, handles.stream_id, stream_id, len);

  len = format_uint64_into_padded_buffer(seqnum, sizeof(seqnum), 0, ' ', 10, sequence->number);
  log_transport_aux_data_add_nv_pair(aux, handles.seqnum, seqnum, len);
}

static void
_parse_sequence(const guchar *value, gsize value_len, LogTransportAuxData *aux, RelaySequence *sequence)
{
  RelayHeaderSequence wire;

  if (value_len != sizeof(wire))
    return;

  memcpy(&wire, value, sizeof(wire));
  sequence->stream_id = GUINT64_FROM_BE(wire.stream_id);
  sequence->number = GUINT64_FROM_BE(wire.number);
  if (sequence->stream_id != 0)
    _add_sequence(sequence, aux);
}

static void
_parse_continuation(const guchar *value, gsize value_len, RelaySequence *sequence)
{
  RelayHeaderContinuation wire;

  if (value_len != sizeof(wire))
    return;

  memcpy(&wire, value, sizeof(wire));
  sequence->previous_connection_id = GUINT32_FROM_BE(wire.previous_connection_id);
  sequence->original_connection_id = GUINT32_FROM_BE(wire.original_connection_id);
  sequence->first_number = GUINT64_FROM_BE(wire.first_number);
}

static void
_parse_rcptid(const guchar *value, gsize value_len, LogTransportAuxData *aux)
{
  RelayHeaderRcptid wire;

  if (value_len != sizeof(wire))
    return;

  memcpy(&wire, value, sizeof(wire));
  guint64 rcptid = ((guint64) GUINT32_FROM_BE(wire.rcptid_high) << 32) | GUINT32_FROM_BE(wire.rcptid_low);
  log_transport_aux_data_set_rcptid(aux, GUINT32_FROM_BE(wire.host_id), rcptid);
}

static gboolean
_parse_values(const guchar *pos, const guchar *end, LogTransportAuxData *aux, RelaySequence *sequence)
{
  while (pos < end)
    {
      RelayHeaderTLV tlv;

      if (end - pos < sizeof(tlv))
        return FALSE;
      memcpy(&tlv, pos, sizeof(tlv));
      pos += sizeof(tlv);

      gsize value_len = GUINT16_FROM_BE(tlv.len);
      if (end - pos < value_len)
        return FALSE;

      guint16 type = GUINT16_FROM_BE(tlv.type);
      if (type == RHT_SEQUENCE)
        _parse_sequence(pos, value_len, aux, sequence);
      else if (type == RHT_CONTINUATION)
        _parse_continuation(pos, value_len, sequence);
      else if (type == RHT_RCPTID)
        _parse_rcptid(pos, value_len, aux);
      else
        _parse_value(type, pos, value_len, aux);
      pos += value_len;
    }
  return TRUE;
}

static void
_set_timestamp(LogTransportAuxData *aux, guint64 recvd_usec)
{
  struct timespec ts =
  {
    .tv_sec = recvd_usec / G_USEC_PER_SEC,
    .tv_nsec = (recvd_usec % G_USEC_PER_SEC) * 1000,
  };
  log_transport_aux_data_set_timestamp(aux, &ts);
}

/* also works on a partial header, to notice as soon as possible that the
 * sender talks something else */
static inline gboolean
_is_magic_valid(const guchar *buf, gsize buf_len)
{
  static const guchar magic_and_version[] = { RELAY_HEADER_MAGIC, RELAY_HEADER_VERSION };

  return memcmp(buf, magic_and_version, MIN(buf_len, sizeof(magic_and_version))) == 0;
}

RelayHeaderParseResult
relay_header_parse(const guchar *buf, gsize buf_len, RelayAddressCache *address_cache,
                   LogTransportAuxData *aux, RelaySequence *sequence,
                   gsize *header_len, guint32 *message_len)
{
  RelayHeaderFixedPart fixed;

  if (!_is_magic_valid(buf, buf_len))
    return RHPR_INVALID;

  if (buf_len < sizeof(fixed))
    return RHPR_NEED_MORE_DATA;
  memcpy(&fixed, buf, sizeof(fixed));

  gsize len = GUINT16_FROM_BE(fixed.header_len);
  if (len < sizeof(fixed) || len > RELAY_HEADER_MAX_LEN)
    return RHPR_INVALID;
  if (buf_len < len)
    return RHPR_NEED_MORE_DATA;

  const guchar *pos = buf + sizeof(fixed);
  const guchar *end = buf + len;

  log_transport_aux_data_reinit(aux);
  memset(sequence, 0, sizeof(*sequence));
  if (!_parse_addresses(fixed.address_family, &pos, end, address_cache, aux) ||
      !_parse_values(pos, end, aux, sequence))
    {
      log_transport_aux_data_reinit(aux);
      return RHPR_INVALID;
    }
  aux->proto = fixed.ip_protocol;
  _set_timestamp(aux, GUINT64_FROM_BE(fixed.recvd_usec));

  *header_len = len;
  *message_len = GUINT32_FROM_BE(fixed.message_len);
  return (GUINT32_FROM_BE(fixed.flags) & RHF_HEARTBEAT) ? RHPR_HEARTBEAT : RHPR_SUCCESS;
}

void
relay_header_global_init(void)
{
  for (gint i = 0; i < G_N_ELEMENTS(relayed_values); i++)
    relayed_values[i].handle = log_msg_get_value_handle(relayed_values[i].name);
  handles.stream_id = log_msg_get_value_handle(".relay.stream_id");
  handles.seqnum = log_msg_get_value_handle(".relay.seqnum");
}

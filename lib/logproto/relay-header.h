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
#ifndef RELAY_HEADER_H_INCLUDED
#define RELAY_HEADER_H_INCLUDED

#include "logmsg/logmsg.h"
#include "transport/transport-aux-data.h"

/*
 * The binary header that precedes each message on transport(relay).  It
 * carries where and how the message was originally received, so that a relay
 * (e.g. a load balancer) remains transparent to the syslog-ng behind it.
 *
 * All integers are in network byte order:
 *
 *     0  u8[3]  magic, F5 'A' 'X' (F5 is never a part of a valid UTF-8 string)
 *     3  u8     version, 1
 *     4  u16    length of the entire header, including the TLVs
 *     6  u8     address family: 0 (unknown), 4 (IPv4) or 6 (IPv6)
 *     7  u8     IP protocol (e.g. IPPROTO_UDP), 0 if unknown
 *     8  u32    length of the message that follows the header
 *    12  u32    flags, see below
 *    16  u64    time of receipt, microseconds since the UNIX epoch, 0 if unknown
 *    24         addresses, depending on the address family: source address,
 *               destination address, u16 source port, u16 destination port
 *               (0, 12 or 36 bytes).  An unknown destination is all zeroes.
 *               TLVs up to the end of the header: u16 type, u16 length, value
 *
 * The header describes the message completely, there's no state associated
 * with the connection.  Anything that is missing from the header is unknown.
 *
 * With transport(relay-udp) each datagram consists of a header and a single
 * message, or only a header in case of a heartbeat.
 *
 * Flags, the rest is sent as zero and ignored by the receiver:
 *
 *     1  heartbeat, sent if there are no messages for a while.  The number in
 *        the sequence is that of the next message, so the receiver notices if
 *        the last ones were lost.  The time is that of sending.
 *
 * The type of a TLV is one of these:
 *
 *     1  $TRANSPORT
 *     2  .tls.x509_cn
 *     3  .tls.x509_o
 *     4  .tls.x509_ou
 *     5  .tls.x509_fp
 *     6  sequence, to detect lost messages: u32 host ID ($HOSTID of the
 *        sender), u32 connection ID (non-zero), u64 number.  The number is
 *        incremented by one for each message.  The next connection to the
 *        same receiver continues with the same IDs, see relay-stream.h.
 *        The receiver stores these in ${.relay.stream_id} (<host ID>@<connection
 *        ID>) and ${.relay.seqnum}.  Together they identify a message, even if it
 *        arrives several times.
 *     7  continuation, sent along with the sequence if the numbering was not
 *        started by this stream but by an earlier one: u32 connection ID of
 *        the stream that this one continues, u32 connection ID of the stream
 *        that started the numbering, u64 number of the first message in this
 *        stream.
 *     8  rcptid, only with use-uniqid(yes): u32 host ID, u64 $RCPTID.  The
 *        receiver takes these over, so $UNIQID remains the same on each
 *        syslog-ng that the message passes through.  As opposed to the sequence,
 *        it doesn't change if the message is sent again after a restart or to
 *        several receivers.
 *
 * To extend the format, add a new TLV: receivers skip the ones they don't
 * recognize.  The version only changes if older receivers must not process
 * the header.
 */

#define RELAY_HEADER_MAX_LEN 2048

/* The addresses of the last message, as they are often the same in the next
 * one.  Must be zero initialized.
 *
 * NOTE: remembering more clients (measured with a 256 entry hash table and 200
 * interleaved clients) is slower than allocating a new address. */
typedef struct _RelayAddressCache
{
  GSockAddr *src_addr;
  GSockAddr *dst_addr;
} RelayAddressCache;

void relay_address_cache_clear(RelayAddressCache *self);

/* the position of a message in the stream of the sender */
typedef struct _RelaySequence
{
  /* the host ID and the connection ID, 0 if the sender does not number its messages */
  guint64 stream_id;
  guint64 number;

  /* The stream that this one continues, the one that started the numbering and
   * the first number in this stream.  All of them are 0 if this stream has
   * started the numbering itself, from 1. */
  guint32 previous_connection_id;
  guint32 original_connection_id;
  guint64 first_number;
} RelaySequence;

typedef enum
{
  RHPR_SUCCESS,

  /* there's no message, @sequence is that of the next one */
  RHPR_HEARTBEAT,
  RHPR_NEED_MORE_DATA,
  RHPR_INVALID,
} RelayHeaderParseResult;

/* Format the header of @msg into @buf, which must have room for
 * RELAY_HEADER_MAX_LEN bytes. Returns the length of the header. */
gsize relay_header_format(const LogMessage *msg, guint32 message_len, const RelaySequence *sequence, guchar *buf);
gsize relay_header_format_heartbeat(const RelaySequence *next, guchar *buf);

/* Parse the header at the start of @buf.  On success the original contents of
 * @aux are dropped, even if the header has nothing to replace them with.
 * @sequence, @header_len and @message_len are only valid on success. */
RelayHeaderParseResult relay_header_parse(const guchar *buf, gsize buf_len, RelayAddressCache *address_cache,
                                          LogTransportAuxData *aux, RelaySequence *sequence,
                                          gsize *header_len, guint32 *message_len);

void relay_header_global_init(void);

#endif

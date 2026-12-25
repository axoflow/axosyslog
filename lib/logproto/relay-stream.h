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
#ifndef RELAY_STREAM_H_INCLUDED
#define RELAY_STREAM_H_INCLUDED

#include "logproto/relay-header.h"

/*
 * Detects the messages lost on their way between two syslog-ng instances.
 *
 * TCP does not lose anything within a connection, but whatever was in the
 * socket buffers is gone when a connection breaks.  To notice this, the
 * numbering of the messages continues on the next connection: a stream is
 * everything that a destination sends to the same server, on any number of
 * connections.  UDP may lose any of the messages, but the numbering is the
 * same.  It is identified by the host ID of the sender and by a
 * connection ID, which belongs to the logical connection and is retained when
 * that is reestablished.
 *
 * The address of the server must always lead to the same syslog-ng.  If
 * there's something in between that distributes the connections, then each
 * receiver takes the messages sent to the others as lost.
 *
 * Both sides keep their streams in memory:
 *   - if the sender restarts, it starts a new stream, so whatever was lost
 *     from the end of the previous one remains unnoticed
 *   - if the receiver restarts, it doesn't know what it had received earlier,
 *     so it starts checking the stream from the first message it gets
 */

/*** sender ***/

/* Get the number of the next message to be sent on the stream @name: continue
 * the one that was released by the previous connection or start a new stream. */
void relay_stream_acquire(const gchar *name, RelaySequence *next);
void relay_stream_release(const gchar *name, const RelaySequence *next);

/*** receiver ***/

/* the number of streams to remember without a connection, separately for
 * connections and for datagrams */
#define RELAY_STREAM_MAX_IDLE 4096

/* Messages with consecutive numbers that arrive on the same connection.  Only
 * the two ends of a run are registered, so there's nothing to synchronize
 * between the connections while messages arrive in order. */
typedef struct _RelayStreamRun RelayStreamRun;

/* These return the number of messages that turned out to be lost.  A gap in
 * front of a run is only final once the earlier runs have ended, as an old
 * connection may still have unread messages when the next one starts.
 *
 * @end is the number following that of the last message in the run. */
guint64 relay_stream_start_run(const RelaySequence *first, RelayStreamRun **run);
guint64 relay_stream_end_run(RelayStreamRun *run, guint64 end);

/*** receiver, datagrams ***/

/* Datagrams may arrive in any order and even on several sockets at the same
 * time, so each message has to be registered.  A missing one is only lost if
 * it doesn't arrive until
 *
 *   - the numbering is about RELAY_DATAGRAM_WINDOW messages ahead, or
 *   - RELAY_DATAGRAM_MAX_DELAY seconds elapsed since the receipt of such a
 *     message, which is only noticed in relay_datagram_stream_expire(), so
 *     that has to be called regularly until it returns FALSE.
 *
 * It remains counted as lost, should it arrive after that.
 *
 * A number that is more than RELAY_DATAGRAM_WINDOW ahead is only taken into
 * account if there's another message close to it, as a single wrong number
 * would make us take all the messages before that as lost. */
#define RELAY_DATAGRAM_WINDOW 16384
#define RELAY_DATAGRAM_MAX_DELAY 5

typedef struct _RelayDatagramStream RelayDatagramStream;

/* the $UNIQID of a message at the sender, rcptid is 0 if it doesn't have one */
typedef struct _RelayUniqid
{
  guint64 rcptid;
  guint32 host_id;
  guint8 __padding[4];
} RelayUniqid;

/* a message that was received, number is 0 if there's no such message */
typedef struct _RelayMessage
{
  guint64 number;
  RelayUniqid uniqid;
} RelayMessage;

/* The messages that turned out to be lost. */
typedef struct _RelayLoss
{
  guint64 count;

  /* the numbers of the first and the last one of them, others in between may
   * have arrived */
  guint64 first;
  guint64 last;

  /* All of them were received by the sender between these two, in microseconds
   * since the UNIX epoch, 0 if unknown.  This is what they can be looked up by
   * at the sender, as it doesn't store the numbers anywhere. */
  guint64 after_usec;
  guint64 before_usec;

  /* The messages received before the first and after the last one of them.
   * These are the closest ones, unless there were several gaps and only some
   * of those are reported here. */
  RelayMessage previous;
  RelayMessage next;
} RelayLoss;

/* Get the stream that @first belongs to, shared by everyone who uses it.  This
 * takes a global lock, so hold on to the stream instead of getting it for each
 * message. */
RelayDatagramStream *relay_datagram_stream_acquire(const RelaySequence *first, time_t now);
void relay_datagram_stream_release(RelayDatagramStream *self);

/* These add the messages that turned out to be lost to @loss.  @recvd_usec is
 * the time when the sender received the message. */
void relay_datagram_stream_receive(RelayDatagramStream *self, guint64 number, const RelayUniqid *uniqid,
                                   guint64 recvd_usec, RelayLoss *loss);
void relay_datagram_stream_receive_heartbeat(RelayDatagramStream *self, guint64 next_number, guint64 sent_usec,
                                             RelayLoss *loss);

/* Returns TRUE if it is not known yet whether all the messages have arrived. */
gboolean relay_datagram_stream_expire(RelayDatagramStream *self, time_t now, RelayLoss *loss);

void relay_stream_global_init(void);
void relay_stream_global_deinit(void);

#endif

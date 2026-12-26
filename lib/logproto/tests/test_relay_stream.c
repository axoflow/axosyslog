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
#include "libtest/persist_lib.h"
#include "libtest/grab-logging.h"

#include "logproto/relay-stream.h"
#include "apphook.h"
#include "host-id.h"

#include <string.h>

#define STREAM 0x1234

extern guint32 global_host_id;

static RelayStreamRun *
_start_run_on(guint64 stream_id, guint64 number, guint64 expected_lost)
{
  RelaySequence first = { .stream_id = stream_id, .number = number };
  RelayStreamRun *run;

  guint64 lost = relay_stream_start_run(&first, &run);
  cr_assert_eq(lost, expected_lost, "unexpected number of lost messages at the start of a run: %d, expected: %d",
               (gint) lost, (gint) expected_lost);
  return run;
}

static RelayStreamRun *
_start_run(guint64 number, guint64 expected_lost)
{
  return _start_run_on(STREAM, number, expected_lost);
}

static void
_end_run(RelayStreamRun *run, guint64 end, guint64 expected_lost)
{
  guint64 lost = relay_stream_end_run(run, end);

  cr_assert_eq(lost, expected_lost, "unexpected number of lost messages at the end of a run: %d, expected: %d",
               (gint) lost, (gint) expected_lost);
}

Test(relay_stream, nothing_is_lost_if_the_next_connection_continues)
{
  _end_run(_start_run(1, 0), 61, 0);
  _end_run(_start_run(61, 0), 101, 0);
  _end_run(_start_run(101, 0), 102, 0);
}

Test(relay_stream, gap_between_connections_is_lost)
{
  _end_run(_start_run(1, 0), 61, 0);
  _end_run(_start_run(101, 40), 201, 0);
  _end_run(_start_run(202, 1), 203, 0);
}

/* we may have been restarted in the middle of the stream */
Test(relay_stream, first_message_seen_is_not_checked)
{
  _end_run(_start_run(1000, 0), 1001, 0);
  _end_run(_start_run(1002, 1), 1003, 0);
}

Test(relay_stream, gap_is_not_final_while_an_earlier_connection_is_open)
{
  RelayStreamRun *first = _start_run(1, 0);
  RelayStreamRun *second = _start_run(101, 0);

  _end_run(first, 101, 0);
  _end_run(second, 201, 0);

  first = _start_run(201, 0);
  second = _start_run(301, 0);
  RelayStreamRun *third = _start_run(401, 0);
  _end_run(second, 391, 0);
  _end_run(first, 261, 40 + 10);
  _end_run(third, 402, 0);
}

Test(relay_stream, repeated_messages_are_not_lost)
{
  _end_run(_start_run(1, 0), 101, 0);

  /* ends before the point where the first connection did */
  _end_run(_start_run(51, 0), 61, 0);
  _end_run(_start_run(61, 0), 101, 0);
  _end_run(_start_run(103, 2), 104, 0);
}

Test(relay_stream, streams_are_independent)
{
  RelayStreamRun *first = _start_run_on(1, 1, 0);
  RelayStreamRun *second = _start_run_on(2, 500, 0);

  _end_run(first, 11, 0);
  _end_run(second, 501, 0);
  _end_run(_start_run_on(1, 12, 1), 13, 0);
  _end_run(_start_run_on(2, 501, 0), 502, 0);
}

Test(relay_stream, streams_unused_for_the_longest_time_are_forgotten)
{
  RelayStreamRun *active = _start_run_on(1, 1, 0);

  for (guint64 id = 2; id < RELAY_STREAM_MAX_IDLE + 2; id++)
    _end_run(_start_run_on(id, 1, 0), 2, 0);

  /* use 2 again, so 3 is the oldest when an additional one arrives */
  _end_run(_start_run_on(2, 3, 1), 4, 0);
  _end_run(_start_run_on(1000000, 1, 0), 2, 0);

  _end_run(_start_run_on(2, 5, 1), 6, 0);
  _end_run(_start_run_on(4, 3, 1), 4, 0);
  _end_run(_start_run_on(3, 3, 0), 4, 0);

  /* never forgotten while there's a connection */
  _end_run(active, 2, 0);
  _end_run(_start_run_on(1, 3, 1), 4, 0);
}

Test(relay_stream, sender_continues_its_stream)
{
  RelaySequence first, other, next;

  relay_stream_acquire("d_node,server1", &first);
  cr_assert_neq(first.stream_id, 0);
  cr_assert_eq(first.number, 1);

  relay_stream_acquire("d_node,server2", &other);
  cr_assert_neq(other.stream_id, first.stream_id);

  first.number = 61;
  relay_stream_release("d_node,server1", &first);
  relay_stream_release("d_node,server2", &other);

  relay_stream_acquire("d_node,server1", &next);
  cr_assert_eq(next.stream_id, first.stream_id);
  cr_assert_eq(next.number, 61);
}

Test(relay_stream, stream_id_consists_of_the_host_id_and_a_connection_id)
{
  RelaySequence next;

  global_host_id = 0xFEDCBA98;
  relay_stream_acquire("d_node,server1", &next);
  cr_assert_eq(next.stream_id >> 32, 0xFEDCBA98);
  cr_assert_neq((guint32) next.stream_id, 0);
}

Test(relay_stream, connections_never_share_a_stream)
{
  RelaySequence first, second;

  relay_stream_acquire("d_node,server1", &first);
  relay_stream_acquire("d_node,server1", &second);
  cr_assert_neq(second.stream_id, first.stream_id);
}

/*** datagrams ***/

#define NOW 1700000000
#define MUCH_LATER (NOW + 1000)

static RelayDatagramStream *
_acquire_datagram_stream(guint64 stream_id, guint64 first_number)
{
  RelaySequence first = { .stream_id = stream_id, .number = first_number };

  return relay_datagram_stream_acquire(&first, NOW);
}

/* the messages reach the sender one second after each other */
#define RECVD_USEC(number) (((guint64) NOW + (number)) * G_USEC_PER_SEC)
#define UNIQID(number) ((RelayUniqid) { .rcptid = 0x100 + (number), .host_id = 0xD4EB0F59 })

/* these return the number of messages lost */
static guint64
_receive_datagram(RelayDatagramStream *stream, guint64 number)
{
  RelayLoss loss = {0};

  relay_datagram_stream_receive(stream, number, &UNIQID(number), RECVD_USEC(number), &loss);
  return loss.count;
}

static guint64
_expire_datagrams(RelayDatagramStream *stream, time_t now)
{
  RelayLoss loss = {0};

  relay_datagram_stream_expire(stream, now, &loss);
  return loss.count;
}

static guint64
_receive_datagrams(RelayDatagramStream *stream, guint64 first, guint64 last)
{
  guint64 lost = 0;

  for (guint64 number = first; number <= last; number++)
    lost += _receive_datagram(stream, number);
  return lost;
}

static void
_assert_lost_datagrams(guint64 lost, guint64 expected)
{
  cr_assert_eq(lost, expected, "unexpected number of lost datagrams: %d, expected: %d", (gint) lost, (gint) expected);
}

/* whatever is missing at this point is lost */
static void
_assert_missing_datagrams(RelayDatagramStream *stream, guint64 expected)
{
  guint64 lost = _expire_datagrams(stream, MUCH_LATER);

  lost += _expire_datagrams(stream, MUCH_LATER + RELAY_DATAGRAM_MAX_DELAY);
  _assert_lost_datagrams(lost, expected);
}

Test(relay_stream, datagrams_received_in_order_are_not_lost)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);

  _assert_lost_datagrams(_receive_datagrams(stream, 1, 3 * RELAY_DATAGRAM_WINDOW + 10), 0);
  _assert_missing_datagrams(stream, 0);
  relay_datagram_stream_release(stream);
}

Test(relay_stream, reordered_datagrams_are_not_lost)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);

  /* 100 99 ... 1 200 199 ... */
  for (guint64 last = 100; last < 3 * RELAY_DATAGRAM_WINDOW; last += 100)
    {
      for (guint64 i = 0; i < 100; i++)
        _assert_lost_datagrams(_receive_datagram(stream, last - i), 0);
    }
  _assert_missing_datagrams(stream, 0);
  relay_datagram_stream_release(stream);
}

Test(relay_stream, datagram_is_lost_once_it_falls_out_of_the_window)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);

  _receive_datagrams(stream, 1, 9);
  /* 10 and 11 are missing */
  _assert_lost_datagrams(_receive_datagrams(stream, 12, RELAY_DATAGRAM_WINDOW), 0);
  _assert_lost_datagrams(_receive_datagram(stream, 10), 0);
  _assert_lost_datagrams(_receive_datagrams(stream, RELAY_DATAGRAM_WINDOW + 1, RELAY_DATAGRAM_WINDOW + 100), 1);

  /* too late, it was already counted */
  _assert_lost_datagrams(_receive_datagram(stream, 11), 0);
  _assert_missing_datagrams(stream, 0);
  relay_datagram_stream_release(stream);
}

Test(relay_stream, gap_longer_than_the_window)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);
  guint64 next = 101 + 5 * RELAY_DATAGRAM_WINDOW + 7;
  guint64 lost = 0;

  lost += _receive_datagrams(stream, 1, 100);
  lost += _receive_datagram(stream, next);
  lost += _receive_datagrams(stream, next + 1, next + 2 * RELAY_DATAGRAM_WINDOW);
  _assert_lost_datagrams(lost, 5 * RELAY_DATAGRAM_WINDOW + 7);
  _assert_missing_datagrams(stream, 0);
  relay_datagram_stream_release(stream);
}

Test(relay_stream, single_wrong_number_is_ignored)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);
  const guint64 wrong_numbers[] = { 1000000, 1000000, G_MAXUINT64, 20000000, G_MAXUINT64 - RELAY_DATAGRAM_WINDOW };

  _receive_datagrams(stream, 1, 10);
  for (gint i = 0; i < G_N_ELEMENTS(wrong_numbers); i++)
    _assert_lost_datagrams(_receive_datagram(stream, wrong_numbers[i]), 0);

  /* what is really lost is still noticed */
  _assert_lost_datagrams(_receive_datagrams(stream, 13, 20), 0);
  _assert_missing_datagrams(stream, 2);
  relay_datagram_stream_release(stream);
}

Test(relay_stream, reordering_after_a_gap_longer_than_the_window)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);
  guint64 lost = _receive_datagrams(stream, 1, 10);

  /* 11-99999 and 100001 are lost */
  lost += _receive_datagram(stream, 100003);
  lost += _receive_datagram(stream, 100000);
  lost += _receive_datagram(stream, 100002);
  lost += _receive_datagrams(stream, 100004, 100010);
  lost += _expire_datagrams(stream, MUCH_LATER);
  lost += _expire_datagrams(stream, MUCH_LATER + RELAY_DATAGRAM_MAX_DELAY);
  _assert_lost_datagrams(lost, 100000 - 11 + 1);
  relay_datagram_stream_release(stream);
}

static guint64
_receive_heartbeat(RelayDatagramStream *stream, guint64 next_number)
{
  RelayLoss loss = {0};

  relay_datagram_stream_receive_heartbeat(stream, next_number, RECVD_USEC(next_number), &loss);
  return loss.count;
}

Test(relay_stream, heartbeat_reveals_the_loss_of_the_last_datagrams)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);

  _receive_datagrams(stream, 1, 10);
  _assert_lost_datagrams(_receive_heartbeat(stream, 11), 0);
  _assert_missing_datagrams(stream, 0);
  relay_datagram_stream_release(stream);

  /* 11-13 are missing, but the last one is just late */
  stream = _acquire_datagram_stream(STREAM, 14);
  _assert_lost_datagrams(_receive_heartbeat(stream, 14), 0);
  _assert_lost_datagrams(_receive_datagram(stream, 13), 0);
  _assert_lost_datagrams(_receive_heartbeat(stream, 14), 0);
  _assert_missing_datagrams(stream, 2);

  /* the next one is not taken as received */
  _receive_datagram(stream, 15);
  _assert_missing_datagrams(stream, 1);
  /* late */
  _assert_lost_datagrams(_receive_heartbeat(stream, 14), 0);
  _assert_missing_datagrams(stream, 0);
  relay_datagram_stream_release(stream);
}

Test(relay_stream, heartbeat_confirms_a_gap_longer_than_the_window)
{
  /* message, then heartbeat; two heartbeats; heartbeat, then message */
  for (gint i = 0; i < 3; i++)
    {
      RelayDatagramStream *stream = _acquire_datagram_stream(STREAM + i, 1);
      guint64 lost = _receive_datagrams(stream, 1, 10);

      _assert_lost_datagrams(i == 0 ? _receive_datagram(stream, 100000) : _receive_heartbeat(stream, 100000), 0);
      lost += i == 2 ? _receive_datagram(stream, 100000) : _receive_heartbeat(stream, i == 0 ? 100001 : 100000);
      lost += _expire_datagrams(stream, MUCH_LATER);
      lost += _expire_datagrams(stream, MUCH_LATER + RELAY_DATAGRAM_MAX_DELAY);
      _assert_lost_datagrams(lost, 100000 - 11);

      /* the next message is not taken as received because of the heartbeats */
      _receive_heartbeat(stream, 100001);
      _expire_datagrams(stream, MUCH_LATER + 2 * RELAY_DATAGRAM_MAX_DELAY);
      _assert_lost_datagrams(_expire_datagrams(stream, MUCH_LATER + 3 * RELAY_DATAGRAM_MAX_DELAY), i == 1 ? 1 : 0);
      relay_datagram_stream_release(stream);
    }
}

/* compare to a trivial implementation, with gaps at all kinds of positions */
Test(relay_stream, every_lost_datagram_is_counted_exactly_once)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);
  GRand *random = g_rand_new_with_seed(42);
  guint64 lost = _receive_datagram(stream, 1);
  guint64 expected = 0;

  for (guint64 number = 2; number < 10 * RELAY_DATAGRAM_WINDOW;)
    {
      guint64 gap = g_rand_int_range(random, 0, 4) == 0 ? g_rand_int_range(random, 1, 200) : 0;

      expected += gap;
      number += gap;

      gint count = g_rand_int_range(random, 1, 200);
      lost += _receive_datagrams(stream, number, number + count - 1);
      /* duplicates don't matter */
      lost += _receive_datagram(stream, number);
      number += count;
    }
  g_rand_free(random);

  lost += _expire_datagrams(stream, MUCH_LATER);
  _assert_lost_datagrams(lost + _expire_datagrams(stream, MUCH_LATER + RELAY_DATAGRAM_MAX_DELAY), expected);
  relay_datagram_stream_release(stream);
}

Test(relay_stream, missing_datagram_is_lost_after_a_while)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);

  _receive_datagram(stream, 1);
  _receive_datagram(stream, 3);
  _assert_lost_datagrams(_expire_datagrams(stream, NOW + RELAY_DATAGRAM_MAX_DELAY), 0);

  /* 3 was received more than RELAY_DATAGRAM_MAX_DELAY ago, 5 was not */
  _receive_datagram(stream, 5);
  _assert_lost_datagrams(_expire_datagrams(stream, NOW + 2 * RELAY_DATAGRAM_MAX_DELAY - 1), 0);
  _assert_lost_datagrams(_expire_datagrams(stream, NOW + 2 * RELAY_DATAGRAM_MAX_DELAY), 1);
  _assert_lost_datagrams(_expire_datagrams(stream, NOW + 3 * RELAY_DATAGRAM_MAX_DELAY), 1);
  _assert_lost_datagrams(_expire_datagrams(stream, NOW + 4 * RELAY_DATAGRAM_MAX_DELAY), 0);
  relay_datagram_stream_release(stream);
}

static void
_assert_neighbours(const RelayLoss *loss, guint64 previous, guint64 next)
{
  cr_assert_eq(loss->previous.number, previous, "unexpected previous: %d, expected: %d",
               (gint) loss->previous.number, (gint) previous);
  cr_assert_eq(loss->next.number, next, "unexpected next: %d, expected: %d", (gint) loss->next.number, (gint) next);
  cr_assert_eq(loss->previous.uniqid.rcptid, previous ? UNIQID(previous).rcptid : 0);
  cr_assert_eq(loss->next.uniqid.rcptid, next ? UNIQID(next).rcptid : 0);
}

static void
_assert_loss(const RelayLoss *loss, guint64 count, guint64 first, guint64 last, guint64 after, guint64 before)
{
  _assert_lost_datagrams(loss->count, count);
  cr_assert_eq(loss->first, first, "unexpected first: %d, expected: %d", (gint) loss->first, (gint) first);
  cr_assert_eq(loss->last, last, "unexpected last: %d, expected: %d", (gint) loss->last, (gint) last);
  cr_assert_eq(loss->after_usec, RECVD_USEC(after));
  cr_assert_eq(loss->before_usec, RECVD_USEC(before));
  _assert_neighbours(loss, first - 1, last + 1);
}

Test(relay_stream, loss_tells_which_messages_to_look_for)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);
  RelayLoss loss = {0};

  _receive_datagrams(stream, 1, 100);
  _expire_datagrams(stream, NOW + 10);
  _expire_datagrams(stream, NOW + 20);

  /* 101-109, 151 and 190-199 are missing */
  _receive_datagrams(stream, 110, 150);
  _receive_datagrams(stream, 152, 189);
  _receive_datagrams(stream, 200, 210);
  relay_datagram_stream_expire(stream, NOW + 30, &loss);
  _assert_lost_datagrams(loss.count, 0);
  relay_datagram_stream_expire(stream, NOW + 40, &loss);
  _assert_loss(&loss, 20, 101, 199, 100, 210);

  /* added to the previous ones */
  _receive_datagram(stream, 212);
  relay_datagram_stream_expire(stream, NOW + 50, &loss);
  relay_datagram_stream_expire(stream, NOW + 60, &loss);
  _assert_loss(&loss, 21, 101, 211, 100, 212);

  memset(&loss, 0, sizeof(loss));
  _receive_datagram(stream, 214);
  relay_datagram_stream_expire(stream, NOW + 70, &loss);
  relay_datagram_stream_expire(stream, NOW + 80, &loss);
  _assert_loss(&loss, 1, 213, 213, 212, 214);
  relay_datagram_stream_release(stream);
}

Test(relay_stream, neighbours_of_lost_datagrams_with_gaps_that_are_not_reported_yet)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);
  RelayLoss loss = {0};

  _receive_datagrams(stream, 1, 3);
  _receive_datagrams(stream, 5, 7);
  _expire_datagrams(stream, NOW + 10);
  _receive_datagram(stream, 9);

  /* they are not the closest ones, but the lost one is between them */
  relay_datagram_stream_expire(stream, NOW + 20, &loss);
  cr_assert_eq(loss.first, 4);
  _assert_neighbours(&loss, 3, 9);

  memset(&loss, 0, sizeof(loss));
  relay_datagram_stream_expire(stream, NOW + 30, &loss);
  cr_assert_eq(loss.first, 8);
  _assert_neighbours(&loss, 3, 9);
  relay_datagram_stream_release(stream);
}

Test(relay_stream, neighbours_of_datagrams_lost_before_a_heartbeat)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);
  RelayLoss loss = {0};

  _receive_datagrams(stream, 1, 3);
  relay_datagram_stream_receive_heartbeat(stream, 6, RECVD_USEC(6), &loss);
  relay_datagram_stream_expire(stream, NOW + 10, &loss);
  relay_datagram_stream_expire(stream, NOW + 20, &loss);
  cr_assert_eq(loss.count, 2);
  _assert_neighbours(&loss, 3, 0);

  memset(&loss, 0, sizeof(loss));
  _receive_datagram(stream, 6);
  relay_datagram_stream_receive_heartbeat(stream, 8, RECVD_USEC(8), &loss);
  _receive_datagram(stream, 8);
  relay_datagram_stream_expire(stream, NOW + 30, &loss);
  relay_datagram_stream_expire(stream, NOW + 40, &loss);
  cr_assert_eq(loss.count, 1);
  _assert_neighbours(&loss, 6, 8);
  relay_datagram_stream_release(stream);
}

Test(relay_stream, datagrams_of_a_stream_may_arrive_on_several_sockets)
{
  RelayDatagramStream *first = _acquire_datagram_stream(STREAM, 1);
  RelayDatagramStream *second = _acquire_datagram_stream(STREAM, 2);
  RelayDatagramStream *other = _acquire_datagram_stream(STREAM + 1, 1);

  cr_assert_eq(first, second);
  cr_assert_neq(first, other);
  relay_datagram_stream_release(second);
  relay_datagram_stream_release(other);

  /* not forgotten between two users either */
  _receive_datagram(first, 1);
  _receive_datagram(first, 3);
  relay_datagram_stream_release(first);
  first = _acquire_datagram_stream(STREAM, 4);
  _receive_datagram(first, 4);
  _assert_missing_datagrams(first, 1);
  relay_datagram_stream_release(first);
}

Test(relay_stream, datagram_streams_unused_for_the_longest_time_are_forgotten)
{
  RelayDatagramStream *active = _acquire_datagram_stream(1, 1);
  _receive_datagrams(active, 1, 2);

  for (guint64 id = 2; id < RELAY_STREAM_MAX_IDLE + 3; id++)
    {
      RelayDatagramStream *stream = _acquire_datagram_stream(id, 1);
      _receive_datagrams(stream, 1, 2);
      relay_datagram_stream_release(stream);
    }

  /* 2 was the oldest one, so we don't know that something was received from that */
  const guint64 ids[] = { 1, 3, 2 };
  const guint64 expected[] = { 1, 1, 3 };
  for (gint i = 0; i < G_N_ELEMENTS(ids); i++)
    {
      RelayDatagramStream *stream = _acquire_datagram_stream(ids[i], 4);
      _receive_datagrams(stream, 4, 5);
      _assert_missing_datagrams(stream, expected[i]);
      relay_datagram_stream_release(stream);
    }
  relay_datagram_stream_release(active);
}

/* the numbering was started by the stream @original_id */
static RelayDatagramStream *
_acquire_next_stream(guint64 stream_id, guint64 previous_id, guint64 original_id, guint64 first_number)
{
  RelaySequence first =
  {
    .stream_id = stream_id, .number = first_number,
    .previous_connection_id = previous_id, .original_connection_id = original_id, .first_number = first_number,
  };

  return relay_datagram_stream_acquire(&first, NOW);
}

static void
_receive_and_release(RelayDatagramStream *stream, guint64 first, guint64 last, guint64 expected_lost)
{
  guint64 lost = _receive_datagrams(stream, first, last);

  lost += _expire_datagrams(stream, MUCH_LATER);
  lost += _expire_datagrams(stream, MUCH_LATER + RELAY_DATAGRAM_MAX_DELAY);
  _assert_lost_datagrams(lost, expected_lost);
  relay_datagram_stream_release(stream);
}

Test(relay_stream, loss_of_the_first_datagrams)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 11);
  RelayLoss loss = {0};

  _receive_datagrams(stream, 11, 20);
  relay_datagram_stream_expire(stream, MUCH_LATER, &loss);
  _assert_lost_datagrams(loss.count, 0);
  relay_datagram_stream_expire(stream, MUCH_LATER + RELAY_DATAGRAM_MAX_DELAY, &loss);
  _assert_lost_datagrams(loss.count, 10);
  cr_assert_eq(loss.first, 1);
  cr_assert_eq(loss.last, 10);
  cr_assert_eq(loss.after_usec, 0);
  cr_assert_eq(loss.before_usec, RECVD_USEC(20));
  cr_assert_eq(loss.previous.number, 0);
  cr_assert_eq(loss.next.number, loss.last + 1);
  relay_datagram_stream_release(stream);

  /* a lot of them */
  _receive_and_release(_acquire_datagram_stream(STREAM + 1, 1000000), 1000000, 1000010, 999999);

  /* just reordered */
  stream = _acquire_datagram_stream(STREAM + 2, 3);
  _receive_datagram(stream, 3);
  _receive_datagram(stream, 2);
  _receive_and_release(stream, 1, 1, 0);

  /* revealed by heartbeats */
  stream = _acquire_datagram_stream(STREAM + 3, 6);
  _receive_heartbeat(stream, 6);
  _receive_heartbeat(stream, 6);
  _assert_missing_datagrams(stream, 5);
  relay_datagram_stream_release(stream);
}

Test(relay_stream, single_datagram_of_a_new_stream_is_not_trusted)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 10000);

  _receive_datagram(stream, 10000);
  _assert_missing_datagrams(stream, 0);

  /* duplicated */
  _receive_datagram(stream, 10000);
  _assert_missing_datagrams(stream, 0);

  /* the first one was wrong */
  _receive_and_release(stream, 100000, 100003, 99999);
}

Test(relay_stream, datagrams_lost_from_the_end_of_the_previous_stream)
{
  RelayDatagramStream *first = _acquire_datagram_stream(1, 1);
  RelayLoss loss = {0};

  _receive_datagrams(first, 1, 10);
  _expire_datagrams(first, NOW + 10);
  _expire_datagrams(first, NOW + 20);

  /* 11-20 are from the first one, 21 and 22 are from the second one */
  RelayDatagramStream *second = _acquire_next_stream(2, 1, 1, 21);
  _receive_datagrams(second, 23, 30);
  relay_datagram_stream_expire(second, MUCH_LATER, &loss);
  relay_datagram_stream_expire(second, MUCH_LATER + RELAY_DATAGRAM_MAX_DELAY, &loss);
  _assert_loss(&loss, 12, 11, 22, 10, 30);
  relay_datagram_stream_release(second);

  /* not reported twice */
  cr_assert_not(relay_datagram_stream_expire(first, MUCH_LATER, &loss));
  _assert_missing_datagrams(first, 0);
  relay_datagram_stream_release(first);

  /* longer than the window */
  _receive_and_release(_acquire_next_stream(3, 2, 1, 40031), 40031, 40040, 40000);
}

Test(relay_stream, previous_stream_was_lost_entirely)
{
  _receive_and_release(_acquire_datagram_stream(1, 1), 1, 10, 0);
  _receive_and_release(_acquire_datagram_stream(100, 1), 1, 15, 0);

  /* 11-20 are from the stream 2, 21-30 are from the stream 3 */
  _receive_and_release(_acquire_next_stream(4, 3, 1, 31), 31, 40, 20);
  _receive_and_release(_acquire_next_stream(5, 4, 1, 41), 41, 50, 0);
}

Test(relay_stream, late_datagrams_of_the_previous_stream)
{
  RelayDatagramStream *first = _acquire_datagram_stream(1, 1);
  _receive_datagrams(first, 1, 7);

  RelayDatagramStream *second = _acquire_next_stream(2, 1, 1, 11);
  _receive_datagrams(second, 11, 12);
  _receive_datagrams(first, 9, 10);
  _receive_heartbeat(first, 11);
  _assert_missing_datagrams(second, 1);
  relay_datagram_stream_release(second);

  /* nobody uses the second one at this point */
  _receive_datagram(first, 14);
  relay_datagram_stream_release(first);
  second = _acquire_next_stream(2, 1, 1, 11);
  _assert_missing_datagrams(second, 1);
  relay_datagram_stream_release(second);
}

/* there was nothing that would have confirmed the last one until the next stream */
Test(relay_stream, single_datagram_of_the_previous_stream_is_not_lost)
{
  _receive_and_release(_acquire_datagram_stream(1, 1), 1, 1, 0);
  _receive_and_release(_acquire_next_stream(2, 1, 1, 2), 2, 3, 0);

  RelayDatagramStream *stream = _acquire_next_stream(2, 1, 1, 2);
  _receive_datagram(stream, 50000);
  relay_datagram_stream_release(stream);
  _receive_and_release(_acquire_next_stream(3, 2, 1, 50001), 50001, 50002, 50000 - 4);

  /* that was a wrong one */
  stream = _acquire_next_stream(3, 2, 1, 50001);
  _receive_datagram(stream, 1000000);
  relay_datagram_stream_release(stream);
  _receive_and_release(_acquire_next_stream(4, 3, 1, 50004), 50004, 50005, 1);
}

static void
_assert_numbering_went_back(RelayDatagramStream *stream, guint64 first, guint64 last, guint64 expected_lost,
                            gboolean expected)
{
  start_grabbing_messages();
  _receive_and_release(stream, first, last, expected_lost);
  stop_grabbing_messages();
  cr_assert_eq(find_grabbed_message("The numbering of messages received from another syslog-ng"), expected);
  reset_grabbed_messages();
}

/* the sender uses the numbers again that were not sent yet at the time of the backup */
Test(relay_stream, old_persist_file_is_restored_on_the_sender)
{
  _receive_and_release(_acquire_datagram_stream(1, 1), 1, 40, 0);

  /* backup made while the first stream was sent, the lost ones are exactly those already used */
  _assert_numbering_went_back(_acquire_next_stream(2, 1, 1, 21), 41, 50, 20, TRUE);
  _assert_numbering_went_back(_acquire_next_stream(3, 2, 1, 51), 52, 60, 1, FALSE);

  /* backup made between the second and the third one */
  _assert_numbering_went_back(_acquire_next_stream(4, 2, 1, 51), 61, 70, 10, TRUE);
  _assert_numbering_went_back(_acquire_next_stream(5, 4, 1, 71), 71, 80, 0, FALSE);

  /* everything was lost from the first one after the backup */
  _receive_and_release(_acquire_datagram_stream(100, 1), 1, 40, 0);
  _assert_numbering_went_back(_acquire_next_stream(102, 101, 100, 21), 41, 50, 20, TRUE);
}

Test(relay_stream, cloned_senders_have_streams_of_their_own)
{
  _receive_and_release(_acquire_datagram_stream(1, 1), 1, 10, 0);

  RelayDatagramStream *original = _acquire_next_stream(2, 1, 1, 11);
  RelayDatagramStream *clone = _acquire_next_stream(3, 1, 1, 11);
  for (guint64 number = 11; number < 100; number++)
    {
      if (number != 50)
        _receive_datagram(original, number);
      _receive_datagram(clone, number);
    }
  _assert_missing_datagrams(original, 1);
  _assert_missing_datagrams(clone, 0);
  relay_datagram_stream_release(original);
  relay_datagram_stream_release(clone);
  _receive_and_release(_acquire_next_stream(4, 2, 1, 100), 101, 110, 1);
  _receive_and_release(_acquire_next_stream(5, 3, 1, 100), 100, 110, 0);
}

/* tests run at the same time, so each of them needs its own persist file */

/* as if syslog-ng was restarted, streams are forgotten even if still in use */
static PersistState *
_restart(PersistState *state)
{
  relay_stream_global_deinit();
  state = restart_persist_state(state);
  relay_stream_global_init();
  cr_assert(relay_datagram_streams_restart_with_state(state));
  return state;
}

Test(relay_stream, datagrams_lost_during_a_restart)
{
  PersistState *state = clean_and_create_persist_state_for_test("test_relay_stream_1.persist");
  RelayLoss loss = {0};

  cr_assert(relay_datagram_streams_restart_with_state(state));
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);
  /* 5 is missing, none of these are settled yet */
  _receive_datagrams(stream, 1, 4);
  _receive_datagrams(stream, 6, 100);
  relay_datagram_stream_release(stream);

  state = _restart(state);
  stream = _acquire_datagram_stream(STREAM, 141);
  _receive_datagrams(stream, 141, 150);
  relay_datagram_stream_expire(stream, MUCH_LATER, &loss);
  relay_datagram_stream_expire(stream, MUCH_LATER + RELAY_DATAGRAM_MAX_DELAY, &loss);
  _assert_loss(&loss, 41, 5, 140, 1, 150);
  relay_datagram_stream_release(stream);

  /* longer than the window */
  state = _restart(state);
  stream = _acquire_datagram_stream(STREAM, 1000000);
  memset(&loss, 0, sizeof(loss));
  relay_datagram_stream_receive(stream, 1000000, &UNIQID(1000000), RECVD_USEC(1000000), &loss);
  relay_datagram_stream_receive(stream, 1000001, &UNIQID(1000001), RECVD_USEC(1000001), &loss);
  relay_datagram_stream_expire(stream, MUCH_LATER, &loss);
  relay_datagram_stream_expire(stream, MUCH_LATER + RELAY_DATAGRAM_MAX_DELAY, &loss);
  _assert_loss(&loss, 1000000 - 151, 151, 999999, 150, 1000001);
  relay_datagram_stream_release(stream);

  /* nothing is counted twice */
  state = _restart(state);
  stream = _acquire_datagram_stream(STREAM, 1000002);
  _receive_datagram(stream, 1000002);
  _assert_missing_datagrams(stream, 0);
  relay_datagram_stream_release(stream);
  relay_stream_global_deinit();
  commit_and_destroy_persist_state(state);
  relay_stream_global_init();
}

Test(relay_stream, nothing_is_lost_if_datagram_streams_are_not_released_before_a_restart)
{
  PersistState *state = clean_and_create_persist_state_for_test("test_relay_stream_2.persist");

  cr_assert(relay_datagram_streams_restart_with_state(state));
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);
  _receive_datagrams(stream, 1, 110);

  state = _restart(state);
  stream = _acquire_datagram_stream(STREAM, 112);
  _receive_datagram(stream, 112);
  _assert_missing_datagrams(stream, 1);
  relay_datagram_stream_release(stream);
  relay_stream_global_deinit();
  commit_and_destroy_persist_state(state);
  relay_stream_global_init();
}

/* the persist file is mapped to another address when it grows */
Test(relay_stream, datagram_streams_work_after_the_persist_file_has_grown)
{
  PersistState *state = clean_and_create_persist_state_for_test("test_relay_stream_3.persist");

  cr_assert(relay_datagram_streams_restart_with_state(state));
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 1);
  _receive_datagrams(stream, 1, 10);

  gpointer map = state->current_map;
  for (gint i = 0; state->current_map == map; i++)
    {
      gchar name[32];

      cr_assert_lt(i, 10000);
      g_snprintf(name, sizeof(name), "other%d", i);
      cr_assert(persist_state_alloc_entry(state, name, 8192));
    }
  _receive_datagrams(stream, 13, 20);
  _assert_missing_datagrams(stream, 2);
  relay_datagram_stream_release(stream);
  relay_stream_global_deinit();
  commit_and_destroy_persist_state(state);
  relay_stream_global_init();
}

Test(relay_stream, datagram_stream_gets_back_into_the_persist_file_when_used_again)
{
  PersistState *state = clean_and_create_persist_state_for_test("test_relay_stream_4.persist");

  cr_assert(relay_datagram_streams_restart_with_state(state));
  for (guint64 id = 1; id <= 2 * RELAY_DATAGRAM_MAX_SAVED_STREAMS; id++)
    {
      RelayDatagramStream *stream = _acquire_datagram_stream(id, 1);
      _receive_datagrams(stream, 1, 2);
      relay_datagram_stream_release(stream);
    }

  /* it was replaced by others, but what it received is still known */
  RelayDatagramStream *stream = _acquire_datagram_stream(1, 4);
  _receive_datagram(stream, 4);
  _assert_missing_datagrams(stream, 1);
  relay_datagram_stream_release(stream);

  state = _restart(state);
  stream = _acquire_datagram_stream(1, 7);
  _receive_datagram(stream, 7);
  _assert_missing_datagrams(stream, 2);
  relay_datagram_stream_release(stream);
  relay_stream_global_deinit();
  commit_and_destroy_persist_state(state);
  relay_stream_global_init();
}

Test(relay_stream, number_of_saved_datagram_streams_is_limited)
{
  PersistState *state = clean_and_create_persist_state_for_test("test_relay_stream_5.persist");

  cr_assert(relay_datagram_streams_restart_with_state(state));
  guint32 size = state->current_size;
  RelayDatagramStream *active = _acquire_datagram_stream(1, 1);
  _receive_datagrams(active, 1, 2);
  for (guint64 id = 2; id <= 3 * RELAY_DATAGRAM_MAX_SAVED_STREAMS; id++)
    {
      RelayDatagramStream *stream = _acquire_datagram_stream(id, 1);
      _receive_datagrams(stream, 1, 2);
      relay_datagram_stream_release(stream);
    }
  relay_datagram_stream_release(active);
  cr_assert_eq(state->current_size, size);

  state = _restart(state);
  const guint64 ids[] = { 1, 3 * RELAY_DATAGRAM_MAX_SAVED_STREAMS, 2 };
  const guint64 expected[] = { 1, 1, 3 };
  for (gint i = 0; i < G_N_ELEMENTS(ids); i++)
    {
      RelayDatagramStream *stream = _acquire_datagram_stream(ids[i], 4);
      _receive_datagrams(stream, 4, 5);
      _assert_missing_datagrams(stream, expected[i]);
      relay_datagram_stream_release(stream);
    }
  relay_stream_global_deinit();
  commit_and_destroy_persist_state(state);
  relay_stream_global_init();
}

Test(relay_stream, senders_are_restarted_any_number_of_times)
{
  PersistState *state = clean_and_create_persist_state_for_test("test_relay_stream_7.persist");

  cr_assert(relay_datagram_streams_restart_with_state(state));
  _receive_and_release(_acquire_datagram_stream(100000, 1), 1, 10, 0);
  _receive_and_release(_acquire_datagram_stream(1, 1), 1, 2, 0);
  guint64 id = 1;
  for (gint i = 0; i < 2 * RELAY_DATAGRAM_MAX_SAVED_STREAMS; i++, id++)
    _receive_and_release(_acquire_next_stream(id + 1, id, 1, 2 * id + 1), 2 * id + 1, 2 * id + 2, 0);

  /* these don't take up more space, so the other stream is still there */
  state = _restart(state);
  _receive_and_release(_acquire_datagram_stream(100000, 12), 12, 12, 1);

  /* both sides were restarted */
  _receive_and_release(_acquire_next_stream(id + 1, id, 1, 2 * id + 11), 2 * id + 11, 2 * id + 12, 10);
  state = _restart(state);
  id++;

  /* the numbering went back, that needs an entry of its own */
  _assert_numbering_went_back(_acquire_next_stream(id + 1, id, 1, 2 * id + 3), 2 * id + 4, 2 * id + 6, 1, TRUE);
  state = _restart(state);
  _assert_numbering_went_back(_acquire_next_stream(id + 1, id, 1, 2 * id + 3), 2 * id + 8, 2 * id + 8, 1, FALSE);
  relay_stream_global_deinit();
  commit_and_destroy_persist_state(state);
  relay_stream_global_init();
}

static void
_receive_from_peer(guint64 stream_id, const gchar *receiver, const gchar *address, time_t last_received)
{
  RelayDatagramStream *stream = _acquire_datagram_stream(stream_id, 1);

  relay_datagram_stream_set_peer(stream, receiver, address);
  relay_datagram_stream_set_last_received(stream, last_received);
  _receive_and_release(stream, 1, 2, 0);
}

static void
_assert_only_peer(const gchar *receiver, guint64 stream_id, const gchar *address, time_t last_received)
{
  GArray *peers = relay_datagram_streams_get_peers(receiver, NOW);

  cr_assert_eq(peers->len, 1);
  const RelayDatagramPeer *peer = &g_array_index(peers, RelayDatagramPeer, 0);
  cr_assert_eq(peer->stream_id, stream_id);
  cr_assert_str_eq(peer->address, address);
  cr_assert_eq(peer->last_received, last_received);
  g_array_free(peers, TRUE);
}

Test(relay_stream, peers_are_known_after_a_restart)
{
  PersistState *state = clean_and_create_persist_state_for_test("test_relay_stream_6.persist");

  cr_assert(relay_datagram_streams_restart_with_state(state));
  _receive_from_peer(1, "s_first", "10.0.0.1", NOW - 3600);
  _receive_from_peer(2, "s_second", "10.0.0.2", NOW - RELAY_DATAGRAM_MAX_SILENCE);
  _receive_from_peer(3, "s_second", "10.0.0.3", NOW - RELAY_DATAGRAM_MAX_SILENCE - 1);

  state = _restart(state);
  _assert_only_peer("s_first", 1, "10.0.0.1", NOW - 3600);
  _assert_only_peer("s_second", 2, "10.0.0.2", NOW - RELAY_DATAGRAM_MAX_SILENCE);

  /* replaced by the next stream */
  RelayDatagramStream *stream = _acquire_next_stream(4, 1, 1, 3);
  relay_datagram_stream_set_peer(stream, "s_first", "10.0.0.4");
  relay_datagram_stream_set_last_received(stream, NOW);
  _receive_and_release(stream, 3, 4, 0);
  _assert_only_peer("s_first", 4, "10.0.0.4", NOW);
  relay_stream_global_deinit();
  commit_and_destroy_persist_state(state);
  relay_stream_global_init();
}

TestSuite(relay_stream, .init = app_startup, .fini = app_shutdown);

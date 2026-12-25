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
  RelayDatagramStream *stream = _acquire_datagram_stream(STREAM, 100);
  guint64 next = 101 + 5 * RELAY_DATAGRAM_WINDOW + 7;
  guint64 lost = 0;

  lost += _receive_datagram(stream, 100);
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
  _receive_datagram(active, 1);

  for (guint64 id = 2; id < RELAY_STREAM_MAX_IDLE + 3; id++)
    {
      RelayDatagramStream *stream = _acquire_datagram_stream(id, 1);
      _receive_datagram(stream, 1);
      relay_datagram_stream_release(stream);
    }

  /* 2 was the oldest one, so its gap remains unnoticed */
  const guint64 ids[] = { 1, 3, 2 };
  const guint64 expected[] = { 1, 1, 0 };
  for (gint i = 0; i < G_N_ELEMENTS(ids); i++)
    {
      RelayDatagramStream *stream = _acquire_datagram_stream(ids[i], 3);
      _receive_datagram(stream, 3);
      _assert_missing_datagrams(stream, expected[i]);
      relay_datagram_stream_release(stream);
    }
  relay_datagram_stream_release(active);
}

TestSuite(relay_stream, .init = app_startup, .fini = app_shutdown);

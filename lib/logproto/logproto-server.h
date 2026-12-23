/*
 * Copyright (c) 2002-2012 Balabit
 * Copyright (c) 1998-2012 Balázs Scheidler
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

#ifndef LOGPROTO_SERVER_H_INCLUDED
#define LOGPROTO_SERVER_H_INCLUDED

#include "logproto.h"
#include "syslog-ng.h"
#include "persist-state.h"
#include "transport/transport-aux-data.h"
#include "ack-tracker/bookmark.h"
#include "stats/stats-cluster-key-builder.h"
#include "stats/stats-counter.h"

typedef struct _LogProtoServer LogProtoServer;
typedef struct _LogProtoServerOptions LogProtoServerOptions;

typedef enum
{
  LPPA_POLL_IO,
  LPPA_FORCE_SCHEDULE_FETCH,
  LPPA_SUSPEND
} LogProtoPrepareAction;

#define LOG_PROTO_SERVER_OPTIONS_SIZE 128

struct _LogProtoServerOptions
{
  void (*destroy)(LogProtoServerOptions *self);
  gboolean initialized;
  gchar *encoding;
  /* maximum message length in bytes */
  gint max_msg_size;
  gboolean trim_large_messages;
  gint64 max_buffer_size;
  gint64 init_buffer_size;
  gint idle_timeout;
  AckTrackerFactory *ack_tracker_factory;
};

typedef union LogProtoServerOptionsStorage
{
  LogProtoServerOptions super;
  gchar __padding[LOG_PROTO_SERVER_OPTIONS_SIZE];
} LogProtoServerOptionsStorage;

gboolean log_proto_server_options_set_encoding(LogProtoServerOptions *s, const gchar *encoding);
void log_proto_server_options_set_ack_tracker_factory(LogProtoServerOptions *s, AckTrackerFactory *factory);
void log_proto_server_options_defaults(LogProtoServerOptions *options);
void log_proto_server_options_storage_defaults(LogProtoServerOptionsStorage *options);
void log_proto_server_options_init(LogProtoServerOptions *options, GlobalConfig *cfg);
void log_proto_server_options_destroy(LogProtoServerOptions *options);

typedef void (*LogProtoServerWakeupFunc)(gpointer user_data);
typedef struct _LogProtoServerWakeupCallback
{
  LogProtoServerWakeupFunc func;
  gpointer user_data;
} LogProtoServerWakeupCallback;

struct _LogProtoServer
{
  LogProtoStatus status;
  const LogProtoServerOptions *options;
  LogTransportStack transport_stack;
  AckTracker *ack_tracker;

  LogProtoServerWakeupCallback wakeup_callback;

  /* To change from one proto implementation to another, store the new one
   * here and return LPS_AGAIN from fetch().
   */
  LogProtoServer *proto_replacement;

  struct
  {
    /* a message larger than log-msg-size() was cut, either trimmed or split */
    StatsCounterItem *message_truncated;
  } metrics;
  /* the message returned by the last fetch() was cut */
  gboolean fetched_message_truncated;

  /* NOTE: a proto that requests write-only readiness while the window is
   * exhausted promises that the fetch() which follows returns no message.  A
   * broken promise trips the window assertion in log_source_post().
   */
  LogProtoPrepareAction (*poll_prepare)(LogProtoServer *s, GIOCondition *cond, gint *timeout);
  gboolean (*restart_with_state)(LogProtoServer *s, PersistState *state, const gchar *persist_name);
  LogProtoStatus (*fetch)(LogProtoServer *s, const guchar **msg, gsize *msg_len, gboolean *may_read,
                          LogTransportAuxData *aux, Bookmark *bookmark);
  /* the counters are unregistered by free_fn */
  void (*register_stats)(LogProtoServer *s, StatsClusterKeyBuilder *kb);
  LogProtoStatus (*fetch_structured)(LogProtoServer *s, LogMessage **msg, LogTransportAuxData *aux, Bookmark *bookmark);
  gboolean (*validate_options)(LogProtoServer *s);
  void (*free_fn)(LogProtoServer *s);
};

static inline gboolean
log_proto_server_validate_options(LogProtoServer *self)
{
  return self->validate_options(self);
}

static inline void
log_proto_server_set_options(LogProtoServer *self, const LogProtoServerOptions *options)
{
  self->options = options;
}

static inline LogProtoPrepareAction
log_proto_server_poll_prepare(LogProtoServer *s, GIOCondition *cond, gint *timeout)
{
  LogProtoPrepareAction result = s->poll_prepare(s, cond, timeout);

  if (result == LPPA_POLL_IO && *timeout < 0)
    *timeout = s->options->idle_timeout;
  return result;
}

static inline gboolean
log_proto_server_restart_with_state(LogProtoServer *s, PersistState *state, const gchar *persist_name)
{
  if (s->restart_with_state)
    return s->restart_with_state(s, state, persist_name);
  return FALSE;
}

static inline LogProtoStatus
log_proto_server_fetch(LogProtoServer *s, const guchar **msg, gsize *msg_len, gboolean *may_read,
                       LogTransportAuxData *aux, Bookmark *bookmark)
{
  s->fetched_message_truncated = FALSE;
  if (s->status == LPS_SUCCESS)
    return s->fetch(s, msg, msg_len, may_read, aux, bookmark);
  return s->status;
}

/* To be called by fetch() when the message it returns was cut at
 * log-msg-size(), either trimmed or split. */
static inline void
log_proto_server_mark_message_truncated(LogProtoServer *s)
{
  stats_counter_inc(s->metrics.message_truncated);
  s->fetched_message_truncated = TRUE;
}

static inline gboolean
log_proto_server_is_fetched_message_truncated(LogProtoServer *s)
{
  return s->fetched_message_truncated;
}

static inline void
log_proto_server_register_stats(LogProtoServer *s, StatsClusterKeyBuilder *kb)
{
  if (s->register_stats)
    s->register_stats(s, kb);
}

static inline gint
log_proto_server_get_fd(LogProtoServer *s)
{
  /* FIXME: Layering violation, as transport may not be fd based at all.
   * But LogReader assumes it is.  */

  return s->transport_stack.fd;
}

static inline void
log_proto_server_reset_error(LogProtoServer *s)
{
  s->status = LPS_SUCCESS;
}

static inline void
log_proto_server_set_wakeup_cb(LogProtoServer *s, LogProtoServerWakeupFunc wakeup, gpointer user_data)
{
  s->wakeup_callback.user_data = user_data;
  s->wakeup_callback.func = wakeup;
}

static inline void
log_proto_server_wakeup_cb_call(LogProtoServerWakeupCallback *wakeup_callback)
{
  if (wakeup_callback->func)
    wakeup_callback->func(wakeup_callback->user_data);
}

static inline gboolean
log_proto_server_is_structured(LogProtoServer *s)
{
  return !!s->fetch_structured;
}

static inline LogProtoStatus
log_proto_server_fetch_structured(LogProtoServer *s, LogMessage **msg, LogTransportAuxData *aux, Bookmark *bookmark)
{
  if (s->status == LPS_SUCCESS)
    return s->fetch_structured(s, msg, aux, bookmark);

  return s->status;
}

AckTrackerFactory *log_proto_server_get_ack_tracker_factory(LogProtoServer *s);
gboolean log_proto_server_is_position_tracked(LogProtoServer *s);

gboolean log_proto_server_validate_options_method(LogProtoServer *s);
void log_proto_server_init(LogProtoServer *s, LogTransport *transport, const LogProtoServerOptions *options);
void log_proto_server_free_method(LogProtoServer *s);
void log_proto_server_free(LogProtoServer *s);
void log_proto_server_register_stats_method(LogProtoServer *s, StatsClusterKeyBuilder *kb);

static inline void
log_proto_server_set_ack_tracker(LogProtoServer *s, AckTracker *ack_tracker)
{
  g_assert(ack_tracker);
  s->ack_tracker = ack_tracker;
}

/* Perform the replacement a fetch() asked for, should be called when fetch
 * returns LPS_AGAIN.  */
static inline gboolean
log_proto_server_apply_replacement(LogProtoServer **proto)
{
  LogProtoServer *old_proto = *proto;
  LogProtoServer *replacement = old_proto->proto_replacement;

  if (!replacement)
    return FALSE;

  old_proto->proto_replacement = NULL;
  log_transport_stack_move(&replacement->transport_stack, &old_proto->transport_stack);
  if (old_proto->ack_tracker)
    log_proto_server_set_ack_tracker(replacement, old_proto->ack_tracker);
  replacement->wakeup_callback = old_proto->wakeup_callback;
  log_proto_server_free(old_proto);

  *proto = replacement;
  return TRUE;
}

#define DEFINE_LOG_PROTO_SERVER(prefix, options...) \
  static LogProtoServer *                                               \
  prefix ## _server_new_wrapper(LogTransport *transport,                \
                                const LogProtoServerOptions *opts,      \
                                StatsClusterKeyBuilder *kb) \
  {                                                                     \
    return prefix ## _server_new(transport, opts);                      \
  }                                                                     \
  static gpointer                                                       \
  prefix ## _server_plugin_construct(Plugin *self)                      \
  {                                                                     \
    static LogProtoServerFactory proto = {                              \
      .construct = prefix ## _server_new_wrapper,               \
      ##options \
    };                                                                  \
    return &proto;                                                      \
  }

#define DEFINE_LOG_PROTO_SERVER_WITH_KB(prefix, options...) \
  static gpointer                                                       \
  prefix ## _server_plugin_construct(Plugin *self)                      \
  {                                                                     \
    static LogProtoServerFactory proto = {                              \
      .construct = prefix ## _server_new,                       \
      ##options \
    };                                                                  \
    return &proto;                                                      \
  }

#define LOG_PROTO_SERVER_PLUGIN(prefix, __name) \
  {             \
    .type = LL_CONTEXT_SERVER_PROTO,            \
    .name = __name,         \
    .construct = prefix ## _server_plugin_construct,  \
  }

#define LOG_PROTO_SERVER_PLUGIN_WITH_GRAMMAR(__parser, __name) \
  {             \
    .type = LL_CONTEXT_SERVER_PROTO,            \
    .name = __name,         \
    .parser = &__parser,  \
  }

typedef struct _LogProtoServerFactory LogProtoServerFactory;

/* @stateful protos are handed the PersistState of the configuration and the
 * persistent name of the driver right after construction, through
 * log_proto_server_restart_with_state().  The name is shared by all
 * connections of the driver, so only declare a proto stateful if its state is
 * really per driver (a session registry for instance) and not per connection.
 * The server side counterpart of LogProtoClientFactory's stateful member.
 */
struct _LogProtoServerFactory
{
  LogProtoServer *(*construct)(LogTransport *transport, const LogProtoServerOptions *options,
                               StatsClusterKeyBuilder *kb);
  gint default_inet_port;
  gboolean stateful;
};

static inline LogProtoServer *
log_proto_server_factory_construct(LogProtoServerFactory *self, LogTransport *transport,
                                   const LogProtoServerOptions *options, StatsClusterKeyBuilder *kb)
{
  return self->construct(transport, options, kb);
}

static inline gboolean
log_proto_server_factory_is_proto_stateful(const LogProtoServerFactory *self)
{
  return self->stateful;
}

LogProtoServerFactory *log_proto_server_get_factory(PluginContext *context, const gchar *name);

const guchar *find_eom(const guchar *s, gsize n);

#endif

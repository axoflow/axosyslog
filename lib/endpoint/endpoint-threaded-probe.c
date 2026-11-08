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

#include "endpoint/endpoint-threaded-probe.h"
#include "mainloop.h"

#include <iv_event.h>

struct _LogDestEndpointThreadedProbeState
{
  /* one reference for the probe, one for its thread */
  gint ref_cnt;
  GMutex lock;
  GCond cond;
  GThread *thread;

  /* protected by lock */
  gboolean request_pending;
  gint timeout;
  gboolean quit;
  gboolean success;
  gchar *error;

  /* posted to the main thread once a request finishes */
  struct iv_event request_done;

  /* main thread only */
  gboolean in_flight;
  gboolean cancelled;
  LogDestEndpointProbeDoneFunc done;
  gpointer done_user_data;
};

static void
_unref(LogDestEndpointThreadedProbe *self)
{
  LogDestEndpointThreadedProbeState *state = self->state;

  if (!g_atomic_int_dec_and_test(&state->ref_cnt))
    return;

  if (self->destroy)
    self->destroy(self);

  g_free(state->error);
  g_cond_clear(&state->cond);
  g_mutex_clear(&state->lock);
  g_free(state);
  log_dest_endpoint_probe_free_method(&self->super);
}

/* runs in the thread of the probe */
static gpointer
_thread_run(gpointer s)
{
  LogDestEndpointThreadedProbe *self = (LogDestEndpointThreadedProbe *) s;
  LogDestEndpointThreadedProbeState *state = self->state;

  g_mutex_lock(&state->lock);
  while (TRUE)
    {
      while (!state->request_pending && !state->quit)
        g_cond_wait(&state->cond, &state->lock);
      if (state->quit)
        break;
      state->request_pending = FALSE;
      gint timeout = state->timeout;
      g_mutex_unlock(&state->lock);

      gchar *error = NULL;
      gboolean success = self->run(self, timeout, &error);

      g_mutex_lock(&state->lock);
      state->success = success;
      g_free(state->error);
      state->error = error;
      /* free() unregisters request_done before setting quit */
      if (!state->quit)
        iv_event_post(&state->request_done);
    }
  g_mutex_unlock(&state->lock);

  _unref(self);
  return NULL;
}

static void
_request_done(gpointer s)
{
  LogDestEndpointThreadedProbe *self = (LogDestEndpointThreadedProbe *) s;
  LogDestEndpointThreadedProbeState *state = self->state;

  state->in_flight = FALSE;
  if (state->cancelled)
    return;

  g_mutex_lock(&state->lock);
  gboolean success = state->success;
  gchar *error = g_strdup(state->error);
  g_mutex_unlock(&state->lock);

  state->done(success, error, state->done_user_data);
  g_free(error);
}

static void
_start(LogDestEndpointProbe *s, gint timeout, LogDestEndpointProbeDoneFunc done, gpointer user_data)
{
  LogDestEndpointThreadedProbe *self = (LogDestEndpointThreadedProbe *) s;
  LogDestEndpointThreadedProbeState *state = self->state;

  /* the previous request outlived its timeout, it should give up soon */
  if (state->in_flight)
    {
      done(FALSE, "the previous request is still running", user_data);
      return;
    }

  state->done = done;
  state->done_user_data = user_data;
  state->cancelled = FALSE;
  state->in_flight = TRUE;

  g_mutex_lock(&state->lock);
  state->request_pending = TRUE;
  state->timeout = timeout;
  g_cond_signal(&state->cond);
  g_mutex_unlock(&state->lock);
}

static void
_cancel(LogDestEndpointProbe *s)
{
  LogDestEndpointThreadedProbe *self = (LogDestEndpointThreadedProbe *) s;

  self->state->cancelled = TRUE;
}

/* does not wait for a request in progress, the thread frees the probe then */
static void
_free(LogDestEndpointProbe *s)
{
  LogDestEndpointThreadedProbe *self = (LogDestEndpointThreadedProbe *) s;
  LogDestEndpointThreadedProbeState *state = self->state;

  if (!state->thread)
    {
      /* the thread was never started */
      state->ref_cnt = 1;
      _unref(self);
      return;
    }

  g_mutex_lock(&state->lock);
  iv_event_unregister(&state->request_done);
  state->quit = TRUE;
  g_cond_signal(&state->cond);
  g_mutex_unlock(&state->lock);

  g_thread_unref(state->thread);
  _unref(self);
}

void
log_dest_endpoint_threaded_probe_start_thread(LogDestEndpointThreadedProbe *self)
{
  LogDestEndpointThreadedProbeState *state = self->state;

  main_loop_assert_main_thread();
  g_assert(self->run);

  iv_event_register(&state->request_done);
  state->thread = g_thread_new("health-check", _thread_run, self);
}

void
log_dest_endpoint_threaded_probe_init_instance(LogDestEndpointThreadedProbe *self, LogDestEndpoint *endpoint)
{
  log_dest_endpoint_probe_init_instance(&self->super, endpoint);
  self->super.start = _start;
  self->super.cancel = _cancel;
  self->super.free_fn = _free;

  LogDestEndpointThreadedProbeState *state = g_new0(LogDestEndpointThreadedProbeState, 1);
  state->ref_cnt = 2;
  g_mutex_init(&state->lock);
  g_cond_init(&state->cond);
  IV_EVENT_INIT(&state->request_done);
  state->request_done.cookie = self;
  state->request_done.handler = _request_done;
  self->state = state;
}

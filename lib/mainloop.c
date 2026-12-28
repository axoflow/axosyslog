/*
 * Copyright (c) 2002-2013 Balabit
 * Copyright (c) 1998-2013 Balázs Scheidler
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
#include "mainloop.h"
#include "mainloop-worker.h"
#include "mainloop-io-worker.h"
#include "mainloop-call.h"
#include "mainloop-control.h"
#include "apphook.h"
#include "cfg.h"
#include "cfg-path.h"
#include "stats/stats-registry.h"
#include "stats/stats-counter.h"
#include "stats/stats-cluster-single.h"
#include "messages.h"
#include "children.h"
#include "control/control-main.h"
#include "reloc.h"
#include "service-management.h"
#include "persist-state.h"
#include "run-id.h"
#include "host-id.h"
#include "debugger/debugger-main.h"
#include "plugin.h"
#include "resolved-configurable-paths.h"
#include "scratch-buffers.h"
#include "timeutils/misc.h"
#include "stats/stats-control.h"
#include "healthcheck/healthcheck-control.h"
#include "signal-handler.h"
#include "file-monitor.h"
#include "compat/valgrind.h"

#include <sys/types.h>
#include <sys/wait.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <iv.h>
#include <iv_signal.h>
#include <iv_event.h>

volatile gint main_loop_workers_running;

/**
 * Processing model
 * ================
 *
 * This comment documents how the work performed by syslog-ng is
 * partitioned between threads. First of all it is useful to know that
 * the configuration is translated to a tree of LogPipe instances, as
 * described in a comment in logpipe.h.
 *
 * The basic assumptions for threading:
 *   - configuration file is parsed in the main thread
 *   - the log pipe tree is built in the main thread
 *   - processing of messages is stalled while the
 *     configuration is reloaded
 *   - the _queue() operation for LogPipe instances can happen in
 *     multiple threads
 *   - notifications across LogPipe instances happen in the main thread
 *
 * This boils down to:
 * ===================
 *   - If not otherwise specified LogPipe derived classes can only be
 *     instantiated (e.g. new()) or initialized/deinitialized (_init/deinit)
 *     in the main thread. Exceptions to this rule are documented below.
 *   - All queue operations finish before either deinit is called.
 *   - Locking is only needed between multiple invocations of _queue()
 *     in parallel threads, and any other main thread activity.
 *
 * Threading model
 * ===============
 *   - the main thread manages the configuration and polls for I/O
 *     using epoll
 *   - whenever an I/O event happens, work may be delegated to worker
 *     threads. Currently only the LogReader/LogWriter classes make use
 *     of worker threads, everything else remains in the main thread
 *     (internal messages, incoming connections, etc).
 *   - _all_ I/O polling must be registered in the main thread (update_watches
 *     and friends)
 *
 */

ThreadId main_thread_handle;
GCond thread_halt_cond;
GMutex workers_running_lock;

struct _MainLoop
{
  /*
   * This variable is used to detect that syslog-ng is being terminated, in which
   * case ongoing reload operations are aborted.
   *
   * The variable is deeply embedded in various mainloop callbacks to get out
   * of an ongoing reload and start doing the termination instead.  A better
   * solution would be to use a queue for intrusive, worker-stopping
   * operations and serialize such tasks so they won't interfere which each other.
   *
   * This interference is now implemented by conditionals scattered around the code.
   *
   * Example:
   *   * reload is now taking two steps (marked R in the figure below)
   *     1) parse the configuration and request worker threads to be stopped
   *     2) apply the configuration once all threads exited
   *   * termination is also taking two steps
   *     1) send out the shutting down message and start waiting 100msec
   *     2) terminate the mainloop
   *
   * The problem happens when reload and termination happen at around the same
   * time and these steps are interleaved.
   *
   *   Normal operation: RRTT (e.g. reload finishes, then termination)
   *   Problematic case: RTRT (e.g. reload starts, termination starts, config apply, terminate)
   *
   * In the problematic case, two independent operations do similar things to
   * the mainloop, and to prevent misfortune we need to handle this case explicitly.
   *
   * Were the two operations serialized by some kind of queue, the problems
   * would be gone.
   */
  gboolean _is_terminating;
  gboolean cfg_inited;
  gboolean last_config_reload_successful;
  time_t last_config_reload_time;
  GPtrArray *last_config_reload_errors;

  /* signal handling */
  struct iv_signal sighup_poll;
  struct iv_signal sigterm_poll;
  struct iv_signal sigint_poll;
  struct iv_signal sigchild_poll;
  struct iv_signal sigusr1_poll;

  struct iv_event exit_requested;

  struct iv_timer exit_timer;
  struct iv_timer exit_force_timer;

  /* Currently running configuration, should not be used outside the mainloop
   * logic. If anything needs access to the GlobalConfig instance at runtime,
   * it needs to save that during initialization.  If anything needs the
   * config being parsed (e.g.  in the bison generated code), it should
   * consult the value of "configuration", which is NULL after the parsing is
   * finished.
   */
  GlobalConfig *current_configuration;

  /* the old configuration that is being reloaded */
  GlobalConfig *old_config;
  /* the pending configuration we wish to switch to */
  GlobalConfig *new_config;

  MainLoopOptions *options;
  ControlServer *control_server;
  FileMonitor *cfg_monitor;

  struct
  {
    StatsCounterItem *info;
    StatsCounterItem *last_reload;
    StatsCounterItem *last_successful_reload;
    StatsCounterItem *last_cfgfile_mtime;
    StatsCounterItem *config_info;
  } metrics;
};

static MainLoop main_loop;


MainLoop *
main_loop_get_instance(void)
{
  return &main_loop;
}

MainLoopOptions *
main_loop_get_options(void)
{
  return main_loop_get_instance()->options;
}

/* called when syslog-ng first starts up */
gboolean
main_loop_initialize_state(GlobalConfig *cfg, const gchar *persist_filename)
{
  cfg->state = persist_state_new(persist_filename);
  persist_state_set_global_error_handler(cfg->state, (gpointer)main_loop_exit, (gpointer)main_loop_get_instance());

  if (!persist_state_start(cfg->state))
    return FALSE;
  if (!run_id_init(cfg->state))
    return FALSE;
  if (!host_id_init(cfg->state))
    return FALSE;

  if (!cfg_init(cfg))
    {
      cfg_deinit(cfg);
      persist_state_cancel(cfg->state);
      return FALSE;
    }

  persist_state_commit(cfg->state);
  return TRUE;
}

gboolean
main_loop_is_terminating(MainLoop *self)
{
  return self->_is_terminating;
}

gboolean
main_loop_was_last_reload_successful(MainLoop *self)
{
  return self->last_config_reload_successful;
}

#define CONFIG_INFO_LABELS_LEN 2

static void
_set_config_info_key(StatsClusterKey *key, StatsClusterLabel *labels, GlobalConfig *cfg)
{
  GString *hash = scratch_buffers_alloc();
  cfg_format_hash(cfg, hash);

  labels[0] = stats_cluster_label("id", cfg->user_config_id ? : "");
  labels[1] = stats_cluster_label("hash", hash->str);
  stats_cluster_single_key_set(key, METRIC(config_info), labels, CONFIG_INFO_LABELS_LEN);
}

/* Must be called with the stats lock held. */
static void
_register_config_info_metric(MainLoop *self, GlobalConfig *cfg)
{
  StatsClusterLabel labels[CONFIG_INFO_LABELS_LEN];
  StatsClusterKey k;

  _set_config_info_key(&k, labels, cfg);
  stats_register_counter(0, &k, SC_TYPE_SINGLE_VALUE, &self->metrics.config_info);
  stats_counter_set(self->metrics.config_info, 1);
}

/* Must be called with the stats lock held.
 *
 * Unregistering is not enough: a static counter is never pruned, so the old
 * configuration would be reported next to the current one. */
static void
_remove_config_info_metric(MainLoop *self, GlobalConfig *cfg)
{
  StatsClusterLabel labels[CONFIG_INFO_LABELS_LEN];
  StatsClusterKey k;

  _set_config_info_key(&k, labels, cfg);
  stats_unregister_counter(&self->metrics.config_info);
  stats_remove_cluster(&k);
}

static void
main_loop_reload_config_finished(MainLoop *self)
{
  app_config_changed();
  self->new_config = NULL;
  self->old_config = NULL;

  /* the configuration is in place and all hooks have run: the threaded
   * workers may start processing messages now */
  cfg_post_config_init(self->current_configuration);
  app_config_started();
}

static void
main_loop_reload_config_revert(gpointer user_data)
{
  MainLoop *self = (MainLoop *) user_data;

  cfg_deinit(self->new_config);
  cfg_persist_config_move(self->new_config, self->old_config);
  if (!cfg_init(self->old_config))
    {
      /* hmm. hmmm, error reinitializing old configuration, we're hosed.
       * Best is to kill ourselves in the hope that the supervisor
       * restarts us.
       */
      kill(getpid(), SIGQUIT);
      g_assert_not_reached();
    }
  persist_config_free(self->old_config->persist);
  self->old_config->persist = NULL;
  cfg_free(self->new_config);
  self->current_configuration = self->old_config;

  main_loop_reload_config_finished(self);
}

static void
_stop_collecting_reload_errors(gint type, gpointer user_data)
{
  collect_reload_errors = FALSE;
}

/* called to apply the new configuration once all I/O worker threads have finished */
static void
main_loop_reload_config_apply(gpointer user_data)
{
  MainLoop *self = (MainLoop *) user_data;

  if (main_loop_is_terminating(self))
    {
      if (self->new_config)
        {
          cfg_free(self->new_config);
          self->new_config = NULL;
        }
      is_reloading_scheduled = FALSE;
      return;
    }

  self->old_config->persist = persist_config_new();
  cfg_deinit(self->old_config);
  cfg_persist_config_move(self->old_config, self->new_config);

  /* The threads have stopped, deinit methods were called, but
   * self->current_configuration still points to the old config.  We either
   * go to the new config is cfg_init() is successful (just below) or revert
   * to the old one if it's not.
   * */

  app_config_stopped();

  collect_reload_errors = TRUE;

  self->last_config_reload_successful = cfg_init(self->new_config);
  if (!self->last_config_reload_successful)
    {
      msg_error("Error initializing new configuration, reverting to old config");
      service_management_publish_status("Error initializing new configuration, using the old config");
      main_loop_reload_config_revert(self);
      return;
    }

  msg_verbose("New configuration initialized");
  persist_config_free(self->new_config->persist);
  self->new_config->persist = NULL;

  stats_lock();
  _remove_config_info_metric(self, self->old_config);
  _register_config_info_metric(self, self->new_config);
  stats_unlock();

  cfg_free(self->old_config);
  self->current_configuration = self->new_config;
  service_management_clear_status();
  msg_notice("Configuration reload request received, reloading configuration");

  stats_counter_set(self->metrics.last_successful_reload, (gsize) self->last_config_reload_time);

  /* this is already running with the new config in place */
  main_loop_reload_config_finished(self);
}

static inline void
_destroy_last_config_reload_errors(MainLoop *self)
{
  if (!self->last_config_reload_errors)
    return;

  g_ptr_array_free(self->last_config_reload_errors, TRUE);
  self->last_config_reload_errors = NULL;
}

/* initiate configuration reload */
gboolean
main_loop_reload_config_prepare(MainLoop *self, GError **error)
{
  g_return_val_if_fail(error == NULL || (*error) == NULL, FALSE);

  self->last_config_reload_successful = FALSE;
  self->last_config_reload_time =  time(NULL);

  if (main_loop_is_terminating(self))
    {
      g_set_error(error, MAIN_LOOP_ERROR, MAIN_LOOP_ERROR_RELOAD_FAILED,
                  "Unable to trigger a reload while a termination is in progress");
      return FALSE;
    }
  if (is_reloading_scheduled)
    {
      g_set_error(error, MAIN_LOOP_ERROR, MAIN_LOOP_ERROR_RELOAD_FAILED,
                  "Unable to trigger a reload while another reload attempt is in progress");
      return FALSE;
    }

  _destroy_last_config_reload_errors(self);

  self->last_config_reload_errors = g_ptr_array_new_with_free_func(g_free);

  service_management_publish_status("Reloading configuration");
  stats_counter_set(self->metrics.last_reload, (gsize) self->last_config_reload_time);

  self->old_config = self->current_configuration;
  self->new_config = cfg_new(0);
  if (!cfg_read_config(self->new_config, resolved_configurable_paths.cfgfilename, NULL))
    {
      cfg_free(self->new_config);
      self->new_config = NULL;
      self->old_config = NULL;
      service_management_publish_status("Error parsing new configuration, using the old config");
      g_set_error(error, MAIN_LOOP_ERROR, MAIN_LOOP_ERROR_RELOAD_FAILED,
                  "Syntax error parsing configuration file");
      return FALSE;
    }
  is_reloading_scheduled = TRUE;
  return TRUE;
}

void
main_loop_reload_config_commence(MainLoop *self)
{
  g_assert(is_reloading_scheduled == TRUE);
  main_loop_worker_sync_call(main_loop_reload_config_apply, self);
}

void
main_loop_reload_config(MainLoop *self)
{
  GError *error = NULL;

  if (!main_loop_reload_config_prepare(self, &error))
    {
      msg_error("Error reloading configuration",
                evt_tag_str("reason", error->message));
      g_clear_error(&error);
      return;
    }
  main_loop_reload_config_commence(self);
}

static void
block_till_workers_exit(void)
{
  gint64 end_time = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;

  g_mutex_lock(&workers_running_lock);
  while (main_loop_workers_running)
    {
      if (!g_cond_wait_until(&thread_halt_cond, &workers_running_lock, end_time))
        {
          /* timeout has passed. */
          fprintf(stderr, "Main thread timed out (15s) while waiting workers threads to exit. "
                          "workers_running: %d. Continuing ...\n", main_loop_workers_running);
          break;
        }
    }

  g_mutex_unlock(&workers_running_lock);
}

GlobalConfig *
main_loop_get_current_config(MainLoop *self)
{
  return self->current_configuration;
}

GlobalConfig *
main_loop_get_pending_new_config(MainLoop *self)
{
  return self->new_config;
}

/* main_loop_verify_config
 * compares active configuration versus config file */

void
main_loop_verify_config(GString *result, MainLoop *self)
{
  const gchar *file_path = resolved_configurable_paths.cfgfilename;
  gchar *config_mem = self -> current_configuration -> original_config -> str;
  GError *err = NULL;
  gchar *file_contents;

  if (!g_file_get_contents(file_path, &file_contents, NULL, &err))
    {
      g_string_assign(result, "Cannot read configuration file: ");
      g_string_append(result, err -> message);
      g_error_free(err);
      err = NULL;
      return;
    }

  if (strcmp(file_contents, config_mem) == 0)
    g_string_assign(result, "Configuration file matches active configuration");
  else
    g_string_assign(result, "Configuration file does not match active configuration");

  g_free(file_contents);
}

void
main_loop_reload_errors_add(MainLoop *self, const gchar *msg)
{
  if (!self->last_config_reload_errors || !main_loop_is_main_thread())
    return;

  g_ptr_array_add(self->last_config_reload_errors, g_strdup(msg));
}

GPtrArray *
main_loop_reload_errors_get(MainLoop *self)
{
  return self->last_config_reload_errors;
}

/************************************************************************************
 * synchronized exit
 ************************************************************************************/

static void
main_loop_exit_finish(gpointer user_data)
{
  MainLoop *self = (MainLoop *) user_data;

  /* deinit the current configuration, as at this point we _know_ that no
   * threads are running.  This will unregister ivykis tasks and timers
   * that could fire while the configuration is being destructed */
  cfg_deinit(self->current_configuration);
  self->cfg_inited = FALSE;
  iv_quit();
}

static void
main_loop_exit_timer_elapsed(gpointer user_data)
{
  MainLoop *self = (MainLoop *) user_data;

  main_loop_worker_sync_call(main_loop_exit_finish, self);
}

static void
main_loop_deinit_cfg(MainLoop *self)
{
  app_pre_shutdown();
  cfg_deinit(self->current_configuration);
  self->cfg_inited = FALSE;

  self->_is_terminating = TRUE;
}

static void
main_loop_exit_initiate(gpointer user_data)
{
  MainLoop *self = (MainLoop *) user_data;

  if (main_loop_is_terminating(self))
    return;

  control_server_cancel_all_workers(self->control_server);

  app_pre_shutdown();

  msg_notice("syslog-ng shutting down",
             evt_tag_str("version", SYSLOG_NG_VERSION));

  IV_TIMER_INIT(&self->exit_timer);
  iv_validate_now();
  self->exit_timer.expires = iv_now;
  self->exit_timer.handler = main_loop_exit_timer_elapsed;
  self->exit_timer.cookie = self;
  timespec_add_msec(&self->exit_timer.expires, 100);
  iv_timer_register(&self->exit_timer);
  self->_is_terminating = TRUE;
}

static void
main_loop_exit_force_timer_elapsed(gpointer user_data)
{
  _exit(1);
}

void
main_loop_exit_force(MainLoop *self)
{
  main_loop_assert_main_thread();

  if (iv_timer_registered(&self->exit_force_timer))
    return;

  msg_warning("Forced shutdown requested, terminating without waiting for the workers",
              evt_tag_int("jobs_running", main_loop_worker_get_running_jobs()),
              evt_tag_int("workers_running", main_loop_workers_running));

  /* let the reply to the control command out before the process is gone */
  iv_validate_now();
  self->exit_force_timer.expires = iv_now;
  self->exit_force_timer.handler = main_loop_exit_force_timer_elapsed;
  self->exit_force_timer.cookie = self;
  timespec_add_msec(&self->exit_force_timer.expires, 100);
  iv_timer_register(&self->exit_force_timer);
}


/************************************************************************************
 * signal handlers
 ************************************************************************************/

static void
sig_hup_handler(gpointer user_data)
{
  MainLoop *self = (MainLoop *) user_data;

  main_loop_reload_config(self);
}

static void
sig_term_handler(gpointer user_data)
{
  MainLoop *self = (MainLoop *) user_data;

  main_loop_exit_initiate(self);
}

static void
sig_int_handler(gpointer user_data)
{
  MainLoop *self = (MainLoop *) user_data;

  main_loop_exit_initiate(self);
  signal_handler_exec_external_handler(SIGINT);
}

static void
sig_child_handler(gpointer user_data)
{
  pid_t pid;
  int status;

  /* this may handle multiple SIGCHLD signals, however it doesn't
   * matter if one or multiple SIGCHLD was received assuming that
   * all exited child process are waited for */

  do
    {
      pid = waitpid(-1, &status, WNOHANG);
      child_manager_sigchild(pid, status);
      signal_handler_exec_external_handler(SIGCHLD);
    }
  while (pid > 0);
}

static void
sig_usr1_handler(gpointer user_data)
{
  app_reopen_files();
}

static void
_ignore_signal(gint signum)
{
  struct sigaction sa;

  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = SIG_IGN;
  sigaction(signum, &sa, NULL);
}

static void
_register_signal_handler(struct iv_signal *signal_poll, gint signum, void (*handler)(void *), gpointer user_data)
{
  IV_SIGNAL_INIT(signal_poll);
  signal_poll->signum = signum;
  signal_poll->cookie = user_data;
  signal_poll->handler = handler;
  iv_signal_register(signal_poll);
}

static void
setup_signals(MainLoop *self)
{
  _ignore_signal(SIGPIPE);
  _register_signal_handler(&self->sighup_poll, SIGHUP, sig_hup_handler, self);
  _register_signal_handler(&self->sigchild_poll, SIGCHLD, sig_child_handler, self);
  _register_signal_handler(&self->sigterm_poll, SIGTERM, sig_term_handler, self);
  _register_signal_handler(&self->sigint_poll, SIGINT, sig_int_handler, self);
  _register_signal_handler(&self->sigusr1_poll, SIGUSR1, sig_usr1_handler, self);
}

/************************************************************************************
 * syslog-ng main loop
 ************************************************************************************/

static void
_register_event(struct iv_event *event, void (*handler)(void *), gpointer user_data)
{
  IV_EVENT_INIT(event);
  event->handler = handler;
  event->cookie = user_data;
  iv_event_register(event);
}

static void
main_loop_init_events(MainLoop *self)
{
  _register_event(&self->exit_requested, main_loop_exit_initiate, self);
}

void
main_loop_exit(MainLoop *self)
{
  iv_event_post(&self->exit_requested);
  return;
}

static void
_register_metrics(MainLoop *self)
{
  /* MainLoop metrics are on stats-level 0 as they "go through" several
   * configuration changes */

  stats_lock();
  StatsClusterKey k;
  stats_cluster_single_key_set(&k, METRIC(last_config_reload_timestamp_seconds), NULL, 0);
  stats_register_counter(0, &k, SC_TYPE_SINGLE_VALUE, &self->metrics.last_reload);

  stats_cluster_single_key_set(&k, METRIC(last_successful_config_reload_timestamp_seconds), NULL, 0);
  stats_register_counter(0, &k, SC_TYPE_SINGLE_VALUE, &self->metrics.last_successful_reload);

  stats_cluster_single_key_set(&k, METRIC(last_config_file_modification_timestamp_seconds), NULL, 0);
  stats_register_counter(0, &k, SC_TYPE_SINGLE_VALUE, &self->metrics.last_cfgfile_mtime);
  stats_unlock();
}

static void
_register_info_metric(MainLoop *self)
{
  gchar host_id[9];
  g_snprintf(host_id, sizeof(host_id), "%08x", host_id_get());

  StatsClusterLabel labels[] =
  {
    stats_cluster_label("package", SYSLOG_NG_PACKAGE_NAME),
    stats_cluster_label("version", SYSLOG_NG_VERSION),
    stats_cluster_label("host_id", host_id),
  };

  stats_lock();
  StatsClusterKey k;
  stats_cluster_single_key_set(&k, METRIC(info), labels, G_N_ELEMENTS(labels));
  stats_register_counter(0, &k, SC_TYPE_SINGLE_VALUE, &self->metrics.info);
  stats_counter_set(self->metrics.info, 1);
  stats_unlock();
}

static void
_unregister_metrics(MainLoop *self)
{
  stats_lock();
  stats_unregister_counter(&self->metrics.info);
  stats_unregister_counter(&self->metrics.last_reload);
  stats_unregister_counter(&self->metrics.last_successful_reload);
  stats_unregister_counter(&self->metrics.last_cfgfile_mtime);
  stats_unregister_counter(&self->metrics.config_info);
  stats_unlock();
}

static gboolean
_cfg_file_modified(const FileMonitorEvent *event, gpointer c)
{
  MainLoop *self = (MainLoop *) c;
  if (event->event == MODIFIED)
    stats_counter_set(self->metrics.last_cfgfile_mtime, (gsize) event->st.st_mtime);

  return TRUE;
}

void
main_loop_init(MainLoop *self, MainLoopOptions *options)
{
  service_management_publish_status("Starting up...");

  g_mutex_init(&workers_running_lock);
  self->options = options;
  scratch_buffers_automatic_gc_init();
  main_loop_worker_init();
  main_loop_io_worker_init();
  main_loop_call_init();
  register_application_hook(AH_CONFIG_POST_INIT, _stop_collecting_reload_errors, NULL, AHM_RUN_REPEAT);

  main_loop_init_events(self);
  IV_TIMER_INIT(&self->exit_force_timer);
  setup_signals(self);

  self->current_configuration = cfg_new(0);

  if (self->options->disable_module_discovery)
    self->current_configuration->use_plugin_discovery = FALSE;

  _register_metrics(self);
}

static inline void
_init_reload_metrics(MainLoop *self)
{
  time_t config_init_time = time(NULL);
  stats_counter_set(self->metrics.last_reload, (gsize) config_init_time);
  stats_counter_set(self->metrics.last_successful_reload, (gsize) config_init_time);
}

/*
 * Returns: exit code to be returned to the calling process, 0 on success.
 */
int
main_loop_read_and_init_config(MainLoop *self)
{
  MainLoopOptions *options = self->options;

  _init_reload_metrics(self);

  if (!cfg_read_config(self->current_configuration, resolved_configurable_paths.cfgfilename, options->preprocess_into))
    {
      return 1;
    }

  if (options->config_id)
    {
      GString *config_id = g_string_sized_new(128);
      cfg_format_id(self->current_configuration, config_id);
      fprintf(stdout, "%s\n", config_id->str);
      g_string_free(config_id, TRUE);
      return 0;
    }

  if (options->list_paths)
    {
      GString *file_list = cfg_path_format_file_list(self->current_configuration, TRUE);
      fputs(file_list->str, stdout);
      g_string_free(file_list, TRUE);
      return 0;
    }

  if (options->syntax_only || options->preprocess_into)
    {
      return 0;
    }

  app_config_stopped();
  if (!main_loop_initialize_state(self->current_configuration, resolved_configurable_paths.persist_file))
    {
      return 2;
    }
  self->cfg_inited = TRUE;

  if (options->check_startup)
    return 0;

  stats_lock();
  _register_config_info_metric(self, self->current_configuration);
  stats_unlock();

  self->cfg_monitor = file_monitor_new(resolved_configurable_paths.cfgfilename);
  file_monitor_add_watch(self->cfg_monitor, _cfg_file_modified, self);
  file_monitor_start_and_check(self->cfg_monitor);

  main_loop_register_control_commands(self);
  stats_register_control_commands();
  healthcheck_register_control_commands();
  return 0;
}

static void
main_loop_free_config(MainLoop *self)
{
  cfg_free(self->current_configuration);
  self->current_configuration = NULL;
}

void
main_loop_deinit(MainLoop *self)
{
  if (main_loop_is_dry_run(self->options) && self->cfg_inited)
    main_loop_deinit_cfg(self);

  main_loop_free_config(self);

  if (self->cfg_monitor)
    {
      file_monitor_stop(self->cfg_monitor);
      file_monitor_free(self->cfg_monitor);
    }

  if (self->control_server)
    control_deinit(self->control_server);

  iv_event_unregister(&self->exit_requested);
  main_loop_call_deinit();
  main_loop_io_worker_deinit();
  main_loop_worker_deinit();
  block_till_workers_exit();
  scratch_buffers_automatic_gc_deinit();
  g_mutex_clear(&workers_running_lock);

  _destroy_last_config_reload_errors(self);
  _unregister_metrics(self);
}

/*
 * Start processing messages: run the AH_RUNNING hooks, then start the
 * threaded workers.  A worker that fails to start aborts the process here,
 * so call this before the startup is reported as successful.
 */
void
main_loop_start(MainLoop *self)
{
  msg_notice("syslog-ng starting up",
             evt_tag_str("version", SYSLOG_NG_VERSION),
             evt_tag_printf("host_id", "%08x", host_id_get()));

  /* the host ID is only known once the persist file is loaded */
  _register_info_metric(self);

  if (self->options->interactive_mode)
    {
      cfg_load_module(self->current_configuration, "mod-python");
      debugger_start(self, self->current_configuration);
    }
  app_running();
  cfg_post_config_init(self->current_configuration);
  app_config_started();

  /* the post_config_init hooks can take long (e.g. filterx JIT code
   * generation), and the control socket is only served from iv_main(): open
   * it last so that clients are refused instead of hanging in the meantime */
  self->control_server = control_init(resolved_configurable_paths.ctlfilename);
}

void
main_loop_run(MainLoop *self)
{
  if (main_loop_is_dry_run(self->options))
    return;

  /* main loop */
  service_management_indicate_readiness();
  service_management_clear_status();
  if (valgrind_get_instrumentation_mode() == VALGRIND_INSTRUMENTATION_RUNNING)
    valgrind_start_instrumentation();
  iv_main();
  service_management_publish_status("Shutting down...");
}

void
main_loop_add_options(GOptionContext *ctx)
{
  main_loop_io_worker_add_options(ctx);
}

void
main_loop_thread_resource_init(void)
{
  g_cond_init(&thread_halt_cond);
  main_thread_handle = get_thread_id();
}

void
main_loop_thread_resource_deinit(void)
{
  g_cond_clear(&thread_halt_cond);
}

GQuark
main_loop_error_quark(void)
{
  return g_quark_from_static_string("main-loop-error-quark");
}

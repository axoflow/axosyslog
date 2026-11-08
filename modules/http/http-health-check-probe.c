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

#include "http-health-check-probe.h"
#include "http.h"
#include "endpoint/endpoint-threaded-probe.h"
#include "mainloop.h"

#include <curl/curl.h>
#include <string.h>

/* options */

typedef struct _HttpRequestProbeOptions
{
  LogDestEndpointProbeOptions super;
  gchar *method;
  gchar *path;
  gchar *body;
  GArray *expected_statuses;
} HttpRequestProbeOptions;

static const gchar *supported_methods[] = { "GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS", NULL };

static gboolean
_is_method_supported(const gchar *method)
{
  for (gint i = 0; supported_methods[i]; i++)
    {
      if (strcmp(supported_methods[i], method) == 0)
        return TRUE;
    }
  return FALSE;
}

gboolean
http_request_probe_options_set_method(LogDestEndpointProbeOptions *s, const gchar *method)
{
  HttpRequestProbeOptions *self = (HttpRequestProbeOptions *) s;
  gchar *upper = g_ascii_strup(method, -1);

  if (!_is_method_supported(upper))
    {
      g_free(upper);
      return FALSE;
    }
  g_free(self->method);
  self->method = upper;
  return TRUE;
}

void
http_request_probe_options_set_path(LogDestEndpointProbeOptions *s, const gchar *path)
{
  HttpRequestProbeOptions *self = (HttpRequestProbeOptions *) s;

  g_free(self->path);
  self->path = path[0] == '/' ? g_strdup(path) : g_strdup_printf("/%s", path);
}

void
http_request_probe_options_set_body(LogDestEndpointProbeOptions *s, const gchar *body)
{
  HttpRequestProbeOptions *self = (HttpRequestProbeOptions *) s;

  g_free(self->body);
  self->body = g_strdup(body);
}

void
http_request_probe_options_add_expected_status(LogDestEndpointProbeOptions *s, glong status)
{
  HttpRequestProbeOptions *self = (HttpRequestProbeOptions *) s;

  g_array_append_val(self->expected_statuses, status);
}

static gboolean
_method_has_body(const gchar *method)
{
  return strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0;
}

gboolean
http_request_probe_options_validate(LogDestEndpointProbeOptions *s, GError **error)
{
  HttpRequestProbeOptions *self = (HttpRequestProbeOptions *) s;

  if (self->body && !_method_has_body(self->method))
    {
      g_set_error(error, LOG_DEST_ENDPOINT_PROBE_ERROR, 0, "http-request() cannot send a body() with %s",
                  self->method);
      return FALSE;
    }
  return TRUE;
}

static void
_format_options(LogDestEndpointProbeOptions *s, GString *result)
{
  HttpRequestProbeOptions *self = (HttpRequestProbeOptions *) s;

  g_string_append_printf(result, "http-request(method(\"%s\") path(\"%s\")", self->method, self->path);
  if (self->expected_statuses->len > 0)
    {
      g_string_append(result, " expect(");
      for (guint i = 0; i < self->expected_statuses->len; i++)
        g_string_append_printf(result, "%s%ld", i ? " " : "", g_array_index(self->expected_statuses, glong, i));
      g_string_append_c(result, ')');
    }
  g_string_append_c(result, ')');
}

/* the probe: curl blocks, so it runs in a thread of its own, see
 * endpoint/endpoint-threaded-probe.h */

typedef struct _HttpRequestProbe
{
  LogDestEndpointThreadedProbe super;
  CURL *curl;
  /* copied from the options, the thread may outlive them */
  GArray *expected_statuses;
} HttpRequestProbe;

static size_t
_discard_body(char *ptr, size_t size, size_t nmemb, void *userdata)
{
  return size * nmemb;
}

static gboolean
_is_status_in(GArray *expected_statuses, glong status)
{
  if (expected_statuses->len == 0)
    return TRUE;

  for (guint i = 0; i < expected_statuses->len; i++)
    {
      if (g_array_index(expected_statuses, glong, i) == status)
        return TRUE;
    }
  return FALSE;
}

/* runs in the thread of the probe */
static gboolean
_run(LogDestEndpointThreadedProbe *s, gint timeout, gchar **error)
{
  HttpRequestProbe *self = (HttpRequestProbe *) s;
  gchar curl_error[CURL_ERROR_SIZE] = "";
  glong status = 0;

  curl_easy_setopt(self->curl, CURLOPT_ERRORBUFFER, curl_error);
  curl_easy_setopt(self->curl, CURLOPT_TIMEOUT, (long) timeout);
  CURLcode result = curl_easy_perform(self->curl);
  curl_easy_setopt(self->curl, CURLOPT_ERRORBUFFER, NULL);

  if (result != CURLE_OK)
    {
      *error = g_strdup(curl_error[0] ? curl_error : curl_easy_strerror(result));
      return FALSE;
    }

  curl_easy_getinfo(self->curl, CURLINFO_RESPONSE_CODE, &status);
  if (!_is_status_in(self->expected_statuses, status))
    {
      *error = g_strdup_printf("unexpected HTTP status %ld", status);
      return FALSE;
    }
  return TRUE;
}

static void
_destroy(LogDestEndpointThreadedProbe *s)
{
  HttpRequestProbe *self = (HttpRequestProbe *) s;

  curl_easy_cleanup(self->curl);
  g_array_free(self->expected_statuses, TRUE);
}

static void
_setup_request(HttpRequestProbeOptions *options, CURL *curl)
{
  if (strcmp(options->method, "HEAD") == 0)
    {
      curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
      return;
    }

  if (_method_has_body(options->method))
    {
      /* copied, as the thread may outlive the options */
      curl_easy_setopt(curl, CURLOPT_COPYPOSTFIELDS, options->body ? : "");
      if (strcmp(options->method, "POST") != 0)
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, options->method);
      return;
    }

  curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
}

static CURL *
_curl_new(HttpRequestProbeOptions *options, HTTPDestinationDriver *driver, LogDestEndpoint *endpoint)
{
  CURL *curl = curl_easy_init();

  http_dd_setup_curl_connection(driver, curl);

  gchar *url = g_strdup_printf("%s%s", log_dest_endpoint_get_key(endpoint), options->path);
  curl_easy_setopt(curl, CURLOPT_URL, url);
  g_free(url);

  _setup_request(options, curl);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, _discard_body);
  return curl;
}

static gboolean
_is_http_destination(LogDestDriver *driver)
{
  /* only http() offers http-request() as its default */
  return driver->new_default_probe_options == http_dd_new_default_probe_options;
}

static LogDestEndpointProbe *
_new_probe(LogDestEndpointProbeOptions *s, LogDestDriver *driver, LogDestEndpoint *endpoint, GError **error)
{
  main_loop_assert_main_thread();

  if (!_is_http_destination(driver))
    {
      g_set_error(error, LOG_DEST_ENDPOINT_PROBE_ERROR, 0, "http-request() works only in http() destinations");
      return NULL;
    }

  HttpRequestProbeOptions *options = (HttpRequestProbeOptions *) s;
  HttpRequestProbe *self = g_new0(HttpRequestProbe, 1);
  log_dest_endpoint_threaded_probe_init_instance(&self->super, endpoint);
  self->super.run = _run;
  self->super.destroy = _destroy;
  self->curl = _curl_new(options, (HTTPDestinationDriver *) driver, endpoint);
  self->expected_statuses = g_array_sized_new(FALSE, FALSE, sizeof(glong), options->expected_statuses->len);
  g_array_append_vals(self->expected_statuses, options->expected_statuses->data, options->expected_statuses->len);
  log_dest_endpoint_threaded_probe_start_thread(&self->super);
  return &self->super.super;
}

static void
_free_options(LogDestEndpointProbeOptions *s)
{
  HttpRequestProbeOptions *self = (HttpRequestProbeOptions *) s;

  g_free(self->method);
  g_free(self->path);
  g_free(self->body);
  g_array_free(self->expected_statuses, TRUE);
}

LogDestEndpointProbeOptions *
http_request_probe_options_new(void)
{
  HttpRequestProbeOptions *self = g_new0(HttpRequestProbeOptions, 1);

  log_dest_endpoint_probe_options_init_instance(&self->super, "http-request");
  self->super.new_probe = _new_probe;
  self->super.format = _format_options;
  self->super.free_fn = _free_options;
  self->method = g_strdup("GET");
  self->path = g_strdup("/");
  self->expected_statuses = g_array_new(FALSE, FALSE, sizeof(glong));
  return &self->super;
}

LogDestEndpointProbeOptions *
http_dd_new_default_probe_options(LogDestDriver *s)
{
  return http_request_probe_options_new();
}

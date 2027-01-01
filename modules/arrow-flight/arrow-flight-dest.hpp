/*
 * Copyright (c) 2026 Axoflow
 * Copyright (c) 2026 Attila Szakacs <attila.szakacs@axoflow.com>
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

#ifndef ARROW_FLIGHT_DEST_HPP
#define ARROW_FLIGHT_DEST_HPP

#include "arrow-flight-dest.h"
#include "arrow-flight-metrics.hpp"

#include "compat/cpp-start.h"
#include "template/templates.h"
#include "logthrdest/logthrdestdrv.h"
#include "compat/cpp-end.h"

#include <arrow/type.h>
#include <arrow/api.h>
#include <arrow/flight/types.h>

#include <string>
#include <vector>
#include <memory>
#include <map>

namespace syslog_ng {
namespace arrow_flight {

struct SchemaField
{
  std::string name;
  std::shared_ptr<arrow::DataType> type;
  LogTemplate *value;

  SchemaField(std::string name_, std::shared_ptr<arrow::DataType> type_, LogTemplate *value_)
    : name(name_), type(type_), value(log_template_ref(value_)) {}

  SchemaField(const SchemaField &a)
    : name(a.name), type(a.type), value(log_template_ref(a.value)) {}

  SchemaField &operator=(const SchemaField &a)
  {
    name = a.name;
    type = a.type;
    log_template_unref(value);
    value = log_template_ref(a.value);
    return *this;
  }

  ~SchemaField()
  {
    log_template_unref(value);
  }
};

struct TLSFile
{
  std::string path;
  std::string content;
};

struct TLSOptions
{
  bool enabled = false;
  TLSFile ca;
  TLSFile cert;
  TLSFile key;
};

class DestinationDriver final
{
public:
  DestinationDriver(ArrowFlightDestDriver *s);
  ~DestinationDriver();
  bool init();
  bool deinit();
  const gchar *format_persist_name();
  const gchar *format_stats_key(StatsClusterKeyBuilder *kb);
  bool handle_response(const arrow::Status &status, LogThreadedResult *ltr);

  void set_url(std::string u)
  {
    this->url = u;
  }

  std::string get_url() const
  {
    if (this->url.find("://") != std::string::npos)
      return this->url;

    return (this->tls.enabled ? "grpc+tls://" : "grpc://") + this->url;
  }

  const arrow::flight::Location &get_location() const
  {
    return this->location;
  }

  void set_path_template(LogTemplate *t)
  {
    log_template_unref(this->path_template);
    this->path_template = log_template_ref(t);
  }

  LogTemplate *get_path_template() const
  {
    return this->path_template;
  }

  void set_batch_bytes(size_t b)
  {
    this->batch_bytes = b;
  }

  size_t get_batch_bytes() const
  {
    return this->batch_bytes;
  }

  void set_keepalive_time(gint t)
  {
    this->keepalive_time = t;
  }

  gint get_keepalive_time() const
  {
    return this->keepalive_time;
  }

  void set_keepalive_timeout(gint t)
  {
    this->keepalive_timeout = t;
  }

  gint get_keepalive_timeout() const
  {
    return this->keepalive_timeout;
  }

  void set_keepalive_max_pings(gint p)
  {
    this->keepalive_max_pings_without_data = p;
  }

  gint get_keepalive_max_pings() const
  {
    return this->keepalive_max_pings_without_data;
  }

  void set_idle_reconnect_timeout(gint t)
  {
    this->idle_reconnect_timeout = t;
  }

  gint get_idle_reconnect_timeout() const
  {
    return this->idle_reconnect_timeout;
  }

  void set_response_action(arrow::StatusCode status_code, ArrowFlightDestResponseAction action)
  {
    this->response_actions[status_code] = action;
  }

  void enable_tls()
  {
    this->tls.enabled = true;
  }

  void set_tls_ca_file(std::string path)
  {
    this->tls.ca.path = path;
  }

  void set_tls_cert_file(std::string path)
  {
    this->tls.cert.path = path;
  }

  void set_tls_key_file(std::string path)
  {
    this->tls.key.path = path;
  }

  const TLSOptions &get_tls() const
  {
    return this->tls;
  }

  LogTemplateOptions &get_template_options()
  {
    return this->template_options;
  }

  void add_string_schema_field(std::string name, LogTemplate *value)
  {
    this->schema_fields.emplace_back(name, arrow::utf8(), value);
  }

  void add_integer_schema_field(std::string name, LogTemplate *value)
  {
    this->schema_fields.emplace_back(name, arrow::int64(), value);
  }

  void add_double_schema_field(std::string name, LogTemplate *value)
  {
    this->schema_fields.emplace_back(name, arrow::float64(), value);
  }

  void add_bool_schema_field(std::string name, LogTemplate *value)
  {
    this->schema_fields.emplace_back(name, arrow::boolean(), value);
  }

  void add_timestamp_schema_field(std::string name, LogTemplate *value)
  {
    this->schema_fields.emplace_back(name, arrow::timestamp(arrow::TimeUnit::NANO, "UTC"), value);
  }

  void add_map_string_string_schema_field(std::string name, LogTemplate *value)
  {
    this->schema_fields.emplace_back(name, arrow::map(arrow::utf8(), arrow::utf8()), value);
  }

  const std::vector<SchemaField> &get_schema_fields() const
  {
    return this->schema_fields;
  }

  const std::shared_ptr<arrow::Schema> &get_arrow_schema() const
  {
    return this->arrow_schema;
  }

  DestDriverMetrics metrics;

private:
  bool init_tls();
  bool load_tls_file(TLSFile &file);

  ArrowFlightDestDriver *super;

  std::string url;
  arrow::flight::Location location;
  LogTemplateOptions template_options;
  LogTemplate *path_template = nullptr;
  std::vector<SchemaField> schema_fields;
  std::shared_ptr<arrow::Schema> arrow_schema;
  size_t batch_bytes = 0;
  gint keepalive_time = -1;
  gint keepalive_timeout = -1;
  gint keepalive_max_pings_without_data = -1;
  gint idle_reconnect_timeout = 0;
  TLSOptions tls;
  std::map<arrow::StatusCode, ArrowFlightDestResponseAction> response_actions;
};

}
}

syslog_ng::arrow_flight::DestinationDriver *arrow_flight_dd_get_cpp(LogDriver *d);

#endif

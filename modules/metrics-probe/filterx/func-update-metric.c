/*
 * Copyright (c) 2024 Axoflow
 * Copyright (c) 2024 Attila Szakacs <attila.szakacs@axoflow.com>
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

#include "func-update-metric.h"
#include "filterx/filterx-metrics.h"
#include "filterx/expr-literal.h"
#include "filterx/filterx-eval.h"
#include "filterx/object-extractor.h"
#include "filterx/object-primitive.h"
#include "stats/stats.h"

#define FILTERX_FUNC_UPDATE_METRIC_USAGE "update_metric(\"key\", labels={\"key\": \"value\"}, increment=1|set=20, level=0)"

typedef struct FilterXFunctionUpdateMetric_
{
  FilterXFunction super;
  FilterXMetrics *metrics;
  gint level;
  gboolean assign_mode;

  struct
  {
    FilterXExpr *expr;
    gint64 literal;
  } value;
} FilterXFunctionUpdateMetric;

static gboolean
_get_value(FilterXFunctionUpdateMetric *self, gint64 *value)
{
  if (!self->value.expr)
    {
      *value = self->value.literal;
      return TRUE;
    }

  FilterXObject *value_obj = filterx_expr_eval_typed(self->value.expr);
  if (!value_obj)
    {
      return FALSE;
    }

  gboolean success = filterx_integer_unwrap(value_obj, value);
  if (!success)
    {
      filterx_eval_push_error_info_printf("Failed to evaluate update_metric()",
                                          "Metric value must be an integer, got: %s",
                                          filterx_object_get_type_name(value_obj));
    }

  filterx_object_unref(value_obj);
  return success;
}

static FilterXObject *
_eval(FilterXExpr *s)
{
  FilterXFunctionUpdateMetric *self = (FilterXFunctionUpdateMetric *) s;

  gboolean success = FALSE;

  gint64 value;
  if (!_get_value(self, &value))
    goto exit;

  /* stats_counter_set does not support negative values */
  if (self->assign_mode && value < 0)
    {
      filterx_eval_push_error_info_printf("Failed to evaluate update_metric()",
                                          "Metric value must be non-negative, got: %" G_GINT64_FORMAT,
                                          value);
      goto exit;
    }

  StatsCounterItem *counter;
  if (!filterx_metrics_get_stats_counter(self->metrics, &counter))
    goto exit;

  if (self->assign_mode)
    stats_counter_set(counter, (gsize) value);
  else
    stats_counter_add(counter, value);
  success = TRUE;

exit:
  if (!success)
    {
      /* It would be nice to introduce a counter for this. */
      filterx_eval_dump_and_clear_errors("FilterX: update_metric() eval error, skipping");
    }

  return filterx_boolean_new(TRUE);
}

static void
_optimize_value(FilterXFunctionUpdateMetric *self)
{
  if (!self->value.expr || !filterx_expr_is_literal(self->value.expr))
    return;

  FilterXObject *value_obj = filterx_literal_get_value(self->value.expr);
  if (!value_obj)
    return;

  gboolean success = filterx_object_extract_integer(value_obj, &self->value.literal);
  filterx_object_unref(value_obj);
  if (!success)
    return;

  filterx_expr_unref(self->value.expr);
  self->value.expr = NULL;
}

static FilterXExpr *
_optimize(FilterXExpr *s)
{
  FilterXFunctionUpdateMetric *self = (FilterXFunctionUpdateMetric *) s;

  _optimize_value(self);
  filterx_metrics_optimize(self->metrics);

  return filterx_function_optimize_method(&self->super);
}

static gboolean
_init(FilterXExpr *s, GlobalConfig *cfg)
{
  FilterXFunctionUpdateMetric *self = (FilterXFunctionUpdateMetric *) s;

  if (!filterx_metrics_init(self->metrics, cfg))
    {
      filterx_expr_deinit(self->value.expr, cfg);
      return FALSE;
    }

  return filterx_function_init_method(&self->super, cfg);
}

static void
_deinit(FilterXExpr *s, GlobalConfig *cfg)
{
  FilterXFunctionUpdateMetric *self = (FilterXFunctionUpdateMetric *) s;
  filterx_metrics_deinit(self->metrics, cfg);
  filterx_function_deinit_method(&self->super, cfg);
}

static void
_free(FilterXExpr *s)
{
  FilterXFunctionUpdateMetric *self = (FilterXFunctionUpdateMetric *) s;

  if (self->metrics)
    filterx_metrics_free(self->metrics);
  filterx_expr_unref(self->value.expr);

  filterx_function_free_method(&self->super);
}

static gboolean
_extract_value_arg(FilterXFunctionUpdateMetric *self, FilterXFunctionArgs *args, GError **error)
{
  FilterXExpr *increment = filterx_function_args_get_named_expr(args, "increment");
  FilterXExpr *set = filterx_function_args_get_named_expr(args, "set");

  if (increment && set)
    {
      filterx_expr_unref(increment);
      filterx_expr_unref(set);
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "increment and set are mutually exclusive. " FILTERX_FUNC_UPDATE_METRIC_USAGE);
      return FALSE;
    }

  if (set)
    {
      self->assign_mode = TRUE;
      self->value.expr = set;
      return TRUE;
    }

  self->value.literal = 1;
  self->value.expr = increment;

  return TRUE;
}

static gboolean
_extract_level_arg(FilterXFunctionUpdateMetric *self, FilterXFunctionArgs *args, GError **error)
{
  gboolean exists;
  gboolean arg_error;
  self->level = filterx_function_args_get_named_literal_integer(args, "level", &exists, &arg_error);

  if (arg_error)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "failed to set level, level must be a literal integer. " FILTERX_FUNC_UPDATE_METRIC_USAGE);
      return FALSE;
    }

  if (!exists)
    self->level = STATS_LEVEL0;

  return TRUE;
}

static gboolean
_init_metrics(FilterXFunctionUpdateMetric *self, FilterXFunctionArgs *args, GError **error)
{
  FilterXExpr *key = filterx_function_args_get_expr(args, 0);
  FilterXExpr *labels = filterx_function_args_get_named_expr(args, "labels");

  self->metrics = filterx_metrics_new(self->level, key, labels);

  filterx_expr_unref(key);
  filterx_expr_unref(labels);

  return !!self->metrics;
}

static gboolean
_extract_args(FilterXFunctionUpdateMetric *self, FilterXFunctionArgs *args, GError **error)
{
  if (filterx_function_args_len(args) != 1)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "invalid number of arguments. " FILTERX_FUNC_UPDATE_METRIC_USAGE);
      return FALSE;
    }

  if (!_extract_value_arg(self, args, error))
    return FALSE;

  if (!_extract_level_arg(self, args, error))
    return FALSE;

  if (!_init_metrics(self, args, error))
    return FALSE;

  return TRUE;
}

static gboolean
_update_metric_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  FilterXFunctionUpdateMetric *self = (FilterXFunctionUpdateMetric *) s;

  if (!filterx_expr_visit(s, &self->value.expr, f, user_data))
    return FALSE;

  if (!filterx_metrics_walk_children(self->metrics, s, f, user_data))
    return FALSE;

  return TRUE;
}

FilterXExpr *
filterx_function_update_metric_new(FilterXFunctionArgs *args, GError **error)
{
  FilterXFunctionUpdateMetric *self = filterx_expr_alloc(FilterXFunctionUpdateMetric);

  filterx_function_init_instance(&self->super, "update_metric", FXE_WORLD);
  self->super.super.eval = _eval;
  self->super.super.optimize = _optimize;
  self->super.super.init = _init;
  self->super.super.deinit = _deinit;
  self->super.super.walk_children = _update_metric_walk;
  self->super.super.free_fn = _free;

  if (!_extract_args(self, args, error) ||
      !filterx_function_args_check(args, error))
    goto error;

  filterx_function_args_free(args);
  return &self->super.super;

error:
  filterx_function_args_free(args);
  filterx_expr_unref(&self->super.super);
  return NULL;
}

FILTERX_FUNCTION(update_metric, filterx_function_update_metric_new);

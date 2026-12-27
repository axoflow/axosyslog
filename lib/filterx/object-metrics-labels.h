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

#ifndef FILTERX_OBJECT_METRICS_LABELS_H_INCLUDED
#define FILTERX_OBJECT_METRICS_LABELS_H_INCLUDED

#include "filterx-object.h"
#include "filterx/expr-function.h"

FILTERX_DECLARE_TYPE(metrics_labels);

/* the most labels a metrics_labels object holds, it keeps sorting and
 * dedup cheap (see stats_cluster_labels_sort()); duplicates take a slot
 * until they are deduped, which happens when the slots run out */
#define FILTERX_METRICS_LABELS_MAX 64

FilterXObject *filterx_object_metrics_labels_new(void);
StatsClusterLabel *filterx_object_metrics_labels_get_value_ref(FilterXObject *s, gsize *len);
void filterx_object_metrics_labels_get_blob(FilterXObject *s, StatsClusterLabelsBlob *blob);
FilterXObject *filterx_simple_function_metrics_labels(FilterXExpr *s, FilterXObject *args[], gsize args_len);
FilterXObject *filterx_simple_function_dedup_metrics_labels(FilterXExpr *s, FilterXObject *args[], gsize args_len);
FilterXExpr *filterx_function_dedup_metrics_labels_new(FilterXFunctionArgs *args, GError **error);

#endif

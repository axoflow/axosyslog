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

#ifndef HEALTH_CHECK_DRIVER_PLUGIN_H_INCLUDED
#define HEALTH_CHECK_DRIVER_PLUGIN_H_INCLUDED

#include "driver.h"
#include "health-check.h"

#define HEALTH_CHECK_PLUGIN_NAME "health-check"

/*
 * health-check() inside a destination driver: once the driver is
 * initialized, each endpoint it sends to gets a health check, see
 * health-check.h.
 */
typedef struct _HealthCheckDriverPlugin HealthCheckDriverPlugin;

HealthCheckDriverPlugin *health_check_driver_plugin_new(void);
LogDestEndpointHealthCheckOptions *health_check_driver_plugin_get_options(HealthCheckDriverPlugin *self);

#endif

/*
 * Copyright (c) 2023 László Várady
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

#ifndef BIGQUERY_PARSER_H_INCLUDED
#define BIGQUERY_PARSER_H_INCLUDED

#include "cfg-parser.h"
#include "driver.h"

extern CfgParser bigquery_parser;
extern CfgParser bigquery_grpc_health_probe_parser;

CFG_PARSER_DECLARE_LEXER_BINDING(bigquery_, BIGQUERY_, LogDriver **)

#endif

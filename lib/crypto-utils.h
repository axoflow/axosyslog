/*
 * Copyright (c) 2002-2013 Balabit
 * Copyright (c) 1998-2012 Balázs Scheidler
 * Copyright (c) 2025 One Identity LLC.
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

#ifndef CRYPTO_UTILS_H_INCLUDED
#define CRYPTO_UTILS_H_INCLUDED

#include "syslog-ng.h"
#include <openssl/evp.h>

const EVP_MD *crypto_fetch_digest(const gchar *name);
void crypto_free_digest(const EVP_MD *md);
guint compose_hash(const EVP_MD *md, GString *const *argv, gint argc, guchar *hash);

#endif

/*
 * Copyright (c) 2002-2011 Balabit
 * Copyright (c) 1998-2011 Balázs Scheidler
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
 */

#ifndef TLS_SUPPORT_H_INCLUDED
#define TLS_SUPPORT_H_INCLUDED

/* this header is about Thread Local Storage and not about Transport Layer Security */

/*
 * Thread local variables of a single .c file:
 *
 *   TLS_BLOCK_START
 *   {
 *     gint counter;
 *   }
 *   TLS_BLOCK_END;
 *
 *   #define counter __tls_deref(counter)
 *
 * Thread local variables that a header exposes, e.g. for an inline fast
 * path, live in a named block.  The header declares it:
 *
 *   TLS_BLOCK_START_NAMED(foo)
 *   {
 *     gint counter;
 *   }
 *   TLS_BLOCK_END_NAMED(foo);
 *
 * exactly one .c file defines it:
 *
 *   TLS_BLOCK_DEFINE(foo);
 *
 * and the variables are accessed as __tls_deref_named(foo, counter).
 *
 * Named blocks use the initial-exec TLS model: a library that defines one
 * (libsyslog-ng) has to be loaded at program start, not with dlopen().
 * Modules can access it.
 */

#include <syslog-ng-config.h>

#ifndef SYSLOG_NG_HAVE_THREAD_KEYWORD

#include <stdlib.h>
#include <pthread.h>

static void *
__tls_init_thread(pthread_key_t key, size_t size)
{
  void *ptr;

  ptr = calloc(1, size);
  if (!ptr)
    abort();

  pthread_setspecific(key, ptr);
  return ptr;
}

static inline void *__tls_deref_helper(pthread_key_t key, size_t size)
{
  void *ptr;

  ptr = pthread_getspecific(key);
  if (!ptr)
    ptr = __tls_init_thread(key, size);
  return ptr;
}

#define TLS_BLOCK_START                                         \
  static pthread_key_t __tls_key;                               \
  static void __attribute__((constructor)) __tls_init_key(void) \
  {                                                             \
    pthread_key_create(&__tls_key, free);                       \
  }                                                             \
                                                                \
  struct __tls_variables

#define TLS_BLOCK_END

#define __tls_deref(var)   (*({ struct __tls_variables *__ptr = __tls_deref_helper(__tls_key, sizeof(struct __tls_variables)); &__ptr->var; }))

#define TLS_BLOCK_START_NAMED(name)                             \
  extern pthread_key_t __tls_key_ ## name;                      \
  struct __tls_variables_ ## name

#define TLS_BLOCK_END_NAMED(name)

#define TLS_BLOCK_DEFINE(name)                                  \
  pthread_key_t __tls_key_ ## name;                             \
  static void __attribute__((constructor))                      \
  __tls_init_key_ ## name(void)                                 \
  {                                                             \
    pthread_key_create(&__tls_key_ ## name, free);              \
  }                                                             \
  extern pthread_key_t __tls_key_ ## name

#define __tls_deref_named(name, var)                                                    \
  (*({                                                                                  \
    struct __tls_variables_ ## name *__ptr =                                            \
      __tls_deref_helper(__tls_key_ ## name, sizeof(struct __tls_variables_ ## name));  \
    &__ptr->var;                                                                        \
  }))

#define __thread #

#else  /* SYSLOG_NG_HAVE_TLS */

#define TLS_BLOCK_START                         \
  struct __tls_variables

#define TLS_BLOCK_END                           \
  ;                                             \
  static __thread struct __tls_variables __tls


#define __tls_deref(var)   (__tls.var)

#define TLS_BLOCK_START_NAMED(name)             \
  struct __tls_variables_ ## name

#define TLS_BLOCK_END_NAMED(name)               \
  ;                                             \
  extern __thread struct __tls_variables_ ## name __tls_ ## name \
  __attribute__((tls_model("initial-exec")))

#define TLS_BLOCK_DEFINE(name)                  \
  __thread struct __tls_variables_ ## name __tls_ ## name \
  __attribute__((tls_model("initial-exec")))

#define __tls_deref_named(name, var)   (__tls_ ## name.var)

#endif

#endif

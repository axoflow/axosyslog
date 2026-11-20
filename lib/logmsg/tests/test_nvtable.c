/*
 * Copyright (c) 2009-2016 Balabit
 * Copyright (c) 2009-2016 Balázs Scheidler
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

#include <criterion/criterion.h>
#include <criterion/new/assert.h>

#include "logmsg/nvtable.h"
#include "apphook.h"
#include "logmsg/logmsg.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define STATIC_VALUES 16
#define STATIC_HANDLE 1
#define STATIC_NAME   "VAL1"
#define DYN_HANDLE 17
#define DYN_NAME "VAL17"

void
assert_nvtable(NVTable *tab, NVHandle handle, gchar *expected_value, gssize expected_length)
{
  const gchar *value;
  gssize length;

  value = nv_table_get_value(tab, handle, &length, NULL);

  cr_assert(eq(i64, length, expected_length),
            "NVTable value mismatch, value=%.*s, expected=%.*s\n",
            (gint) length, value, (gint) expected_length, expected_value);

  cr_assert(eq(mem, ((struct cr_mem)
  {
    .data = value, .size = expected_length
  }),
  ((struct cr_mem)
  {
    .data = expected_value, .size = expected_length
  })),
  "NVTable value mismatch, value=%.*s, expected=%.*s\n",
  (gint) length, value, (gint) expected_length, expected_value);
}


TestSuite(nvtable, .init = app_startup, .fini = app_shutdown);

/* NVRegistry */
/* testcases:
 *
 *   - static names will have the lowest numbered handles, starting with 1
 *   - registering the same name will always map to the same handle
 *   - adding an alias and looking up an NV pair by alias should return the same handle
 *   - NV pairs cannot have the zero-length string as a name
 *   - NV pairs cannot have names longer than 255 characters
 *   - no more than predefined number of NV pairs are supported
 *   -
 */

#define TEST_NVHANDLE_MAX_VALUE 10
Test(nvtable, test_nv_registry)
{
  NVRegistry *reg;
  gint i, j;
  NVHandle handle, prev_handle;
  const gchar *name;
  gssize len;
  const gchar *builtins[] = { "BUILTIN1", "BUILTIN2", "BUILTIN3", NULL };

  reg = nv_registry_new(builtins, TEST_NVHANDLE_MAX_VALUE);

  for (i = 0; builtins[i]; i++)
    {
      handle = nv_registry_alloc_handle(reg, builtins[i]);
      cr_assert(eq(i64, handle, (i+1)));
      name = nv_registry_get_handle_name(reg, handle, &len);
      cr_assert(eq(str, name, builtins[i]));
      cr_assert(eq(i64, strlen(name), len));
    }

  for (i = 4; i < TEST_NVHANDLE_MAX_VALUE + 1; i++)
    {
      gchar dyn_name[16];

      g_snprintf(dyn_name, sizeof(dyn_name), "DYN%05d", i);

      /* try to look up the same name multiple times */
      prev_handle = 0;
      for (j = 0; j < 4; j++)
        {
          handle = nv_registry_alloc_handle(reg, dyn_name);
          g_assert(prev_handle == 0 || (handle == prev_handle));
          prev_handle = handle;
        }
      name = nv_registry_get_handle_name(reg, handle, &len);
      g_assert(strcmp(name, dyn_name) == 0);
      g_assert(strlen(name) == len);

      g_snprintf(dyn_name, sizeof(dyn_name), "ALIAS%05d", i);
      nv_registry_add_alias(reg, handle, dyn_name);
      handle = nv_registry_alloc_handle(reg, dyn_name);
      g_assert(handle == prev_handle);
    }

  for (i = TEST_NVHANDLE_MAX_VALUE; i >= 4; i--)
    {
      gchar dyn_name[16];

      g_snprintf(dyn_name, sizeof(dyn_name), "DYN%05d", i);

      /* try to look up the same name multiple times */
      prev_handle = 0;
      for (j = 0; j < 4; j++)
        {
          handle = nv_registry_alloc_handle(reg, dyn_name);
          g_assert(prev_handle == 0 || (handle == prev_handle));
          prev_handle = handle;
        }
      name = nv_registry_get_handle_name(reg, handle, &len);
      g_assert(strcmp(name, dyn_name) == 0);
      g_assert(strlen(name) == len);
    }

  handle = nv_registry_alloc_handle(reg, "too-many-values");
  cr_assert(eq(u32, handle, 0));

  nv_registry_free(reg);
}

/*
 *  - NVTable direct values
 *    - set/get static NV entries
 *      - new NV entry
 *        - entries that fit into the current NVTable
 *        - entries that do not fit into the current NVTable
 *      - overwrite direct NV entry
 *        - value that fits into the current entry
 *        - value that doesn't fit into the current entry, but fits into NVTable
 *        - value that doesn't fit into the current entry and neither to NVTable
 *      - overwrite indirect NV entry: not possible as static entries cannot be indirect
 *
 *    - set/get dynamic NV entries
 *      - new NV entry
 *        - entries that fit into the current NVTable
 *        - entries that do not fit into the current NVTable
 *      - overwrite direct NV entry
 *        - value that fits into the current entry
 *        - value that doesn't fit into the current entry, but fits into NVTable
 *        - value that doesn't fit into the current entry and neither to NVTable
 *      - overwrite indirect NV entry
 *        - value that fits into the current entry
 *        - value that doesn't fit into the current entry, but fits into NVTable
 *        - value that doesn't fit into the current entry and neither to NVTable
 */

Test(nvtable, test_nvtable_direct)
{
  NVTable *tab;
  NVHandle handle;
  gchar value[1024], name[16];
  gboolean success;
  gint i;
  guint16 used;
  guint32 memory_needed = 0;

  for (i = 0; i < sizeof(value); i++)
    value[i] = 'A' + (i % 26);

  handle = STATIC_HANDLE;
  do
    {
      g_snprintf(name, sizeof(name), "VAL%d", handle);

      /*************************************************************/
      /* new NV entry */
      /*************************************************************/

      /* one that fits */
      tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 256);
      success = nv_table_add_value(tab, handle, name, strlen(name), value, 128, 0, NULL, &memory_needed);
      cr_assert(success);
      assert_nvtable(tab, handle, value, 128);
      nv_table_unref(tab);

      /* one that is too large */
      memory_needed = 0;
      tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 256);
      success = nv_table_add_value(tab, handle, name, strlen(name), value, 512, 0, NULL, &memory_needed);
      cr_assert(not(success));
      cr_assert(gt(u32, memory_needed, 512));
      nv_table_unref(tab);

      /*************************************************************/
      /* overwrite NV entry */
      /*************************************************************/

      /* one that fits, but realloced size wouldn't fit */
      tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 192);
      success = nv_table_add_value(tab, handle, name, strlen(name), value, 128, 0, NULL, &memory_needed);
      cr_assert(success);
      used = tab->used;

      success = nv_table_add_value(tab, handle, name, strlen(name), value, 64, 0, NULL, &memory_needed);
      cr_assert(success);
      cr_assert(eq(u32, tab->used, used));
      assert_nvtable(tab, handle, value, 64);
      nv_table_unref(tab);

      /* one that is too large for the given entry, but still fits in the NVTable */
      tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 256);
      success = nv_table_add_value(tab, handle, name, strlen(name), value, 64, 0, NULL, &memory_needed);
      cr_assert(success);
      used = tab->used;

      success = nv_table_add_value(tab, handle, name, strlen(name), value, 128, 0, NULL, &memory_needed);
      cr_assert(success);
      cr_assert(gt(u32, tab->used, used));
      assert_nvtable(tab, handle, value, 128);
      nv_table_unref(tab);

      /* one that is too large for the given entry, and also for the NVTable */
      tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 256);
      success = nv_table_add_value(tab, handle, name, strlen(name), value, 64, 0, NULL, &memory_needed);
      cr_assert(success);

      memory_needed = 0;
      success = nv_table_add_value(tab, handle, name, strlen(name), value, 512, 0, NULL, &memory_needed);
      cr_assert(not(success));
      cr_assert(gt(u32, memory_needed, 512));
      assert_nvtable(tab, handle, value, 64);
      nv_table_unref(tab);

      /*************************************************************/
      /* overwrite indirect entry */
      /*************************************************************/

      if (handle > STATIC_VALUES)
        {
          /* we can only test this with dynamic entries */

          /* setup code: add static and a dynamic-indirect entry */
          tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 192);
          success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
          cr_assert(success);
          success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                                &(NVReferencedSlice)
          {
            STATIC_HANDLE, 1, 126
          }, 0, NULL, &memory_needed);
          cr_assert(success);
          used = tab->used;

          /* store a direct entry over the indirect one */
          success = nv_table_add_value(tab, handle, name, strlen(name), value, 1, 0, NULL, &memory_needed);
          cr_assert(success);
          cr_assert(eq(u32, tab->used, used));
          assert_nvtable(tab, STATIC_HANDLE, value, 128);
          assert_nvtable(tab, handle, value, 1);

          nv_table_unref(tab);

          /* setup code: add static and a dynamic-indirect entry */
          tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 256);
          success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 64, 0, NULL, &memory_needed);
          cr_assert(success);
          success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                                &(NVReferencedSlice)
          {
            STATIC_HANDLE, 1, 63
          }, 0, NULL, &memory_needed);
          cr_assert(success);

          used = tab->used;

          /* store a direct entry over the indirect one, we don't fit in the allocated space */
          success = nv_table_add_value(tab, handle, name, strlen(name), value, 128, 0, NULL, &memory_needed);
          cr_assert(success);
          cr_assert(gt(u32, tab->used, used));
          assert_nvtable(tab, STATIC_HANDLE, value, 64);
          assert_nvtable(tab, handle, value, 128);

          nv_table_unref(tab);

          /* setup code: add static and a dynamic-indirect entry */
          tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 256);
          success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 64, 0, NULL, &memory_needed);
          cr_assert(success);
          success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                                &(NVReferencedSlice)
          {
            STATIC_HANDLE, 1, 62
          }, 0, NULL, &memory_needed);
          cr_assert(success);
          used = tab->used;

          /* store a direct entry over the indirect one, we don't fit in the allocated space */
          success = nv_table_add_value(tab, handle, name, strlen(name), value, 256, 0, NULL, &memory_needed);
          cr_assert(not(success));
          assert_nvtable(tab, STATIC_HANDLE, value, 64);
          assert_nvtable(tab, handle, value + 1, 62);

          nv_table_unref(tab);

        }

      handle += STATIC_VALUES;
    }
  while (handle < 2 * STATIC_VALUES);
}

/*
 *  - indirect values
 *    - indirect static values are not possible
 *    - set/get dynamic NV entries that refer to direct entries
 *      - new NV entry
 *        - entries that fit into the current NVTable
 *        - entries that do not fit into the current NVTable
 *      - overwrite indirect NV entry
 *        - value always fits to a current NV entry, no other cases
 *      - overwrite direct NV entry
 *        - value that fits into the current entry
 *        - value that doesn't fit into the current entry, but fits into NVTable
 *        - value that doesn't fit into the current entry and neither to NVTable
 *    - set/get dynamic NV entries that refer to indirect entry, they become direct entries
 *      - new NV entry
 *        - entries that fit into the current NVTable
 *        - entries that do not fit into the current NVTable
 *      - overwrite indirect NV entry
 *        - value that fits into the current entry
 *        - value that doesn't fit into the current entry, but fits into NVTable
 *        - value that doesn't fit into the current entry and neither to NVTable
 *      - overwrite direct NV entry
 *        - value that fits into the current entry
 *        - value that doesn't fit into the current entry, but fits into NVTable
 *        - value that doesn't fit into the current entry and neither to NVTable
 *    - set/get dynamic NV entries that refer to a non-existent entry
 *        -
 */
Test(nvtable, test_nvtable_indirect)
{
  NVTable *tab;
  NVHandle handle;
  gchar value[1024], name[16];
  gboolean success;
  guint32 memory_needed;
  gint i;
  guint16 used;

  for (i = 0; i < sizeof(value); i++)
    value[i] = 'A' + (i % 26);

  handle = DYN_HANDLE+1;
  g_snprintf(name, sizeof(name), "VAL%d", handle);
  fprintf(stderr, "Testing indirect values, name: %s, handle: %d\n", name, handle);

  /*************************************************************/
  /*************************************************************/
  /* indirect entries that refer to direct entries */
  /*************************************************************/
  /*************************************************************/

  /*************************************************************/
  /* new NV entry */
  /*************************************************************/

  /* one that fits */
  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 192);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  assert_nvtable(tab, STATIC_HANDLE, value, 128);
  assert_nvtable(tab, handle, value + 1, 126);
  nv_table_unref(tab);

  /* one that is too large */

  /* NOTE: the sizing of the NVTable can easily be broken, it is sized
     to make it possible to store one direct entry */

  tab = nv_table_new(STATIC_VALUES, 0, 138+3);  // direct: +3
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(not(success));

  nv_table_unref(tab);

  /*************************************************************/
  /* overwrite NV entry */
  /*************************************************************/

  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 192);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  used = tab->used;

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 62
  }, 0, NULL, &memory_needed);

  cr_assert(success);
  cr_assert(eq(u32, used, tab->used));
  assert_nvtable(tab, STATIC_HANDLE, value, 128);
  assert_nvtable(tab, handle, value + 1, 62);
  nv_table_unref(tab);


  /*************************************************************/
  /* overwrite direct entry */
  /*************************************************************/

  /* the new entry fits to the space allocated to the old */

  /* setup code: add static and a dynamic-direct entry */
  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 256);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value(tab, handle, name, strlen(name), value, 64, 0, NULL, &memory_needed);
  cr_assert(success);
  used = tab->used;

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  cr_assert(eq(u32, tab->used, used));
  assert_nvtable(tab, STATIC_HANDLE, value, 128);
  assert_nvtable(tab, handle, value + 1, 126);

  nv_table_unref(tab);

  /* the new entry will not fit to the space allocated to the old */

  /* setup code: add static and a dynamic-direct entry */
  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 256);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value(tab, handle, name, strlen(name), value, 1, 0, NULL, &memory_needed);
  cr_assert(success);
  used = tab->used;

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  cr_assert(gt(u32, tab->used, used));
  assert_nvtable(tab, STATIC_HANDLE, value, 128);
  assert_nvtable(tab, handle, value + 1, 126);

  nv_table_unref(tab);

  /* the new entry will not fit to the space allocated to the old and neither to the NVTable */

  /* setup code: add static and a dynamic-direct entry */
  tab = nv_table_new(STATIC_VALUES, 1, 154+3+4);  // direct: +3, indirect: +4
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value(tab, handle, name, strlen(name), value, 1, 0, NULL, &memory_needed);
  cr_assert(success);

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(not(success));
  assert_nvtable(tab, STATIC_HANDLE, value, 128);
  assert_nvtable(tab, handle, value, 1);

  nv_table_unref(tab);

  /*************************************************************/
  /*************************************************************/
  /* indirect entries that refer to indirect entries */
  /*************************************************************/
  /*************************************************************/


  /*************************************************************/
  /* new NV entry */
  /*************************************************************/

  /* one that fits */
  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 256);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value_indirect(tab, DYN_HANDLE, DYN_NAME, strlen(DYN_NAME),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    DYN_HANDLE, 1, 122
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  assert_nvtable(tab, STATIC_HANDLE, value, 128);
  assert_nvtable(tab, DYN_HANDLE, value + 1, 126);
  assert_nvtable(tab, handle, value + 2, 122);
  nv_table_unref(tab);

  /* one that is too large */
  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 192);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value_indirect(tab, DYN_HANDLE, DYN_NAME, strlen(DYN_NAME),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    DYN_HANDLE, 1, 122
  }, 0, NULL, &memory_needed);
  cr_assert(not(success));
  assert_nvtable(tab, STATIC_HANDLE, value, 128);
  assert_nvtable(tab, DYN_HANDLE, value + 1, 126);
  assert_nvtable(tab, handle, "", 0);
  nv_table_unref(tab);

  /*************************************************************/
  /* overwrite indirect NV entry */
  /*************************************************************/


  /* we fit to the space of the old */
  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 256);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value_indirect(tab, DYN_HANDLE, DYN_NAME, strlen(DYN_NAME),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  used = tab->used;

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    DYN_HANDLE, 1, 1
  }, 0, NULL, &memory_needed);
  cr_assert(success);

  cr_assert(eq(u32, tab->used, used));
  assert_nvtable(tab, STATIC_HANDLE, value, 128);
  assert_nvtable(tab, DYN_HANDLE, value + 1, 126);
  assert_nvtable(tab, handle, value + 2, 1);
  nv_table_unref(tab);

  /* the new entry will not fit to the space allocated to the old */

  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 256);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value_indirect(tab, DYN_HANDLE, DYN_NAME, strlen(DYN_NAME),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  used = tab->used;

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    DYN_HANDLE, 1, 16
  }, 0, NULL, &memory_needed);
  cr_assert(success);

  cr_assert(gt(u32, tab->used, used));
  assert_nvtable(tab, STATIC_HANDLE, value, 128);
  assert_nvtable(tab, DYN_HANDLE, value + 1, 126);
  assert_nvtable(tab, handle, value + 2, 16);
  nv_table_unref(tab);

  /* one that is too large */

  tab = nv_table_new(STATIC_VALUES, 4, 256);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value_indirect(tab, DYN_HANDLE, DYN_NAME, strlen(DYN_NAME),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  used = tab->used;

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    DYN_HANDLE, 1, 124
  }, 0, NULL, &memory_needed);
  cr_assert(not(success));

  cr_assert(eq(u32, tab->used, used));
  assert_nvtable(tab, STATIC_HANDLE, value, 128);
  assert_nvtable(tab, DYN_HANDLE, value + 1, 126);
  assert_nvtable(tab, handle, value + 1, 126);
  nv_table_unref(tab);

  /*************************************************************/
  /* overwrite direct NV entry */
  /*************************************************************/


  /* we fit to the space of the old */
  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 256);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value_indirect(tab, DYN_HANDLE, DYN_NAME, strlen(DYN_NAME),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value(tab, handle, name, strlen(name), value, 64, 0, NULL, &memory_needed);
  cr_assert(success);
  used = tab->used;

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    DYN_HANDLE, 1, 16
  }, 0, NULL, &memory_needed);
  cr_assert(success);

  cr_assert(eq(u32, tab->used, used));
  assert_nvtable(tab, STATIC_HANDLE, value, 128);
  assert_nvtable(tab, DYN_HANDLE, value + 1, 126);
  assert_nvtable(tab, handle, value + 2, 16);
  nv_table_unref(tab);


  /* the new entry will not fit to the space allocated to the old */

  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 256);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value_indirect(tab, DYN_HANDLE, DYN_NAME, strlen(DYN_NAME),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value(tab, handle, name, strlen(name), value, 16, 0, NULL, &memory_needed);
  cr_assert(success);
  used = tab->used;

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    DYN_HANDLE, 1, 32
  }, 0, NULL, &memory_needed);
  cr_assert(success);

  cr_assert(gt(u32, tab->used, used));
  assert_nvtable(tab, STATIC_HANDLE, value, 128);
  assert_nvtable(tab, DYN_HANDLE, value + 1, 126);
  assert_nvtable(tab, handle, value + 2, 32);
  nv_table_unref(tab);

  /* one that is too large */

  tab = nv_table_new(STATIC_VALUES, 4, 256);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value_indirect(tab, DYN_HANDLE, DYN_NAME, strlen(DYN_NAME),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value(tab, handle, name, strlen(name), value, 16, 0, NULL, &memory_needed);
  cr_assert(success);
  used = tab->used;

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    DYN_HANDLE, 1, 124
  }, 0, NULL, &memory_needed);
  cr_assert(not(success));

  cr_assert(eq(u32, tab->used, used));
  assert_nvtable(tab, STATIC_HANDLE, value, 128);
  assert_nvtable(tab, DYN_HANDLE, value + 1, 126);
  assert_nvtable(tab, handle, value, 16);
  nv_table_unref(tab);

  /*************************************************************/
  /* indirect that refers to non-existent entry */
  /*************************************************************/
  /* one that fits */
  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 192);
  used = tab->used;

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  cr_assert(eq(u32, used, tab->used));
  assert_nvtable(tab, STATIC_HANDLE, "", 0);
  assert_nvtable(tab, handle, "", 0);
  nv_table_unref(tab);
}

/*
 *
 *  - other corner cases
 *    - set zero length value in direct value
 *      - add a zero-length value to non-existing entry
 *      - add a zero-length value to an existing entry that is not zero-length
 *      - add a zero-length value to an existing entry that is zero-length
 *    - set zero length value in an indirect value
 *
 * - change an entry that is referenced by other entries
 */
Test(nvtable, test_nvtable_others)
{
  NVTable *tab;
  NVHandle handle;
  gchar value[1024], name[16];
  gboolean success;
  guint32 memory_needed;
  gint i;

  for (i = 0; i < sizeof(value); i++)
    value[i] = 'A' + (i % 26);

  handle = DYN_HANDLE+1;
  g_snprintf(name, sizeof(name), "VAL%d", handle);
  fprintf(stderr, "Testing other cases, name: %s, handle: %d\n", name, handle);

  /* one that fits */
  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 256);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value + 32, 32, 0, NULL, &memory_needed);
  cr_assert(success);

  assert_nvtable(tab, STATIC_HANDLE, value + 32, 32);
  assert_nvtable(tab, handle, value + 1, 126);
  nv_table_unref(tab);

  /* one that doesn't fit */
  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 192);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value, 128, 0, NULL, &memory_needed);
  cr_assert(success);

  success = nv_table_add_value_indirect(tab, handle, name, strlen(name),
                                        &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 126
  }, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, 4, value + 32, 32, 0, NULL, &memory_needed);
  cr_assert(not(success));

  assert_nvtable(tab, STATIC_HANDLE, value, 128);
  assert_nvtable(tab, handle, value + 1, 126);
  nv_table_unref(tab);
}

Test(nvtable, test_nvtable_lookup)
{
  NVTable *tab;
  NVHandle handle;
  gchar name[16];
  gboolean success;
  guint32 memory_needed;
  gint i;
  NVHandle handles[100];
  gint x;

  srand(time(NULL));
  for (x = 0; x < 100; x++)
    {
      /* test dynamic lookup */
      tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 4096);

      for (i = 0; i < 100; i++)
        {
          do
            {
              handle = rand() & 0x8FFF;
            }
          while (handle == 0);
          g_snprintf(name, sizeof(name), "VAL%d", handle);
          success = nv_table_add_value(tab, handle, name, strlen(name), name, strlen(name), 0, NULL, &memory_needed);
          g_assert(success);
          handles[i] = handle;
        }

      for (i = 99; i >= 0; i--)
        {
          handle = handles[i];
          g_snprintf(name, sizeof(name), "VAL%d", handle);
          assert_nvtable(tab, handles[i], name, strlen(name));
          g_assert(nv_table_is_value_set(tab, handles[i]));

        }
      cr_assert(not(nv_table_is_value_set(tab, 0xFE00)));
      nv_table_unref(tab);
    }
}

Test(nvtable, test_nvtable_clone_grows_the_cloned_structure)
{
  NVTable *tab, *tab_clone;
  gboolean success;
  guint32 memory_needed;

  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 64);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, strlen(STATIC_NAME), "value", 5, 0, NULL, &memory_needed);
  cr_assert(success);
  assert_nvtable(tab, STATIC_HANDLE, "value", 5);

  tab_clone = nv_table_clone(tab, 256);
  assert_nvtable(tab_clone, STATIC_HANDLE, "value", 5);
  cr_assert(lt(u32, tab->size, tab_clone->size));
  nv_table_unref(tab_clone);
  nv_table_unref(tab);
}

Test(nvtable, test_nvtable_clone_cannot_grow_nvtable_larger_than_nvtable_max_bytes)
{
  NVTable *tab, *tab_clone;
  gboolean success;
  guint32 memory_needed;

  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 1024);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, strlen(STATIC_NAME), "value", 5, 0, NULL, &memory_needed);
  cr_assert(success);
  assert_nvtable(tab, STATIC_HANDLE, "value", 5);

  tab_clone = nv_table_clone(tab, NV_TABLE_MAX_BYTES);
  assert_nvtable(tab_clone, STATIC_HANDLE, "value", 5);
  cr_assert(lt(u32, tab->size, tab_clone->size));
  cr_assert(le(u32, tab_clone->size, NV_TABLE_MAX_BYTES));
  nv_table_unref(tab_clone);
  nv_table_unref(tab);
}

Test(nvtable, test_nvtable_clone_borrowed_copies_values_into_the_caller_supplied_space)
{
  NVTable *tab, *tab_clone;
  gboolean success;
  guint32 memory_needed;

  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 64);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, strlen(STATIC_NAME), "value", 5, 0, NULL, &memory_needed);
  cr_assert(success);
  success = nv_table_add_value(tab, DYN_HANDLE, DYN_NAME, strlen(DYN_NAME), "dynvalue", 8, 0, NULL, &memory_needed);
  cr_assert(success);

  gsize space_len = nv_table_get_clone_size(tab, 0);
  gpointer space = g_malloc(space_len);

  tab_clone = nv_table_clone_borrowed(tab, space, space_len);
  cr_assert(eq(ptr, tab_clone, space));
  cr_assert(tab_clone->borrowed);
  cr_assert(eq(int, tab_clone->ref_cnt, 1));
  assert_nvtable(tab_clone, STATIC_HANDLE, "value", 5);
  assert_nvtable(tab_clone, DYN_HANDLE, "dynvalue", 8);

  /* the clone has its own storage */
  success = nv_table_add_value(tab_clone, STATIC_HANDLE, STATIC_NAME, strlen(STATIC_NAME), "changed", 7, 0, NULL,
                               &memory_needed);
  cr_assert(success);
  assert_nvtable(tab_clone, STATIC_HANDLE, "changed", 7);
  assert_nvtable(tab, STATIC_HANDLE, "value", 5);

  /* unref leaves the borrowed space to its owner */
  nv_table_unref(tab_clone);
  g_free(space);
  nv_table_unref(tab);
}

Test(nvtable, test_nvtable_clone_borrowed_moves_to_its_own_allocation_when_it_grows)
{
  NVTable *tab, *tab_clone;
  gboolean success;
  guint32 memory_needed;
  gchar long_value[2048];

  memset(long_value, 'x', sizeof(long_value));

  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 64);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, strlen(STATIC_NAME), "value", 5, 0, NULL, &memory_needed);
  cr_assert(success);

  gsize space_len = nv_table_get_clone_size(tab, 0);
  gpointer space = g_malloc(space_len);

  tab_clone = nv_table_clone_borrowed(tab, space, space_len);
  success = nv_table_add_value(tab_clone, DYN_HANDLE, DYN_NAME, strlen(DYN_NAME), long_value, sizeof(long_value), 0,
                               NULL, &memory_needed);
  cr_assert_not(success);

  cr_assert(nv_table_realloc(&tab_clone, memory_needed));
  cr_assert(ne(ptr, tab_clone, space));
  cr_assert_not(tab_clone->borrowed);

  success = nv_table_add_value(tab_clone, DYN_HANDLE, DYN_NAME, strlen(DYN_NAME), long_value, sizeof(long_value), 0,
                               NULL, &memory_needed);
  cr_assert(success);
  assert_nvtable(tab_clone, STATIC_HANDLE, "value", 5);
  assert_nvtable(tab_clone, DYN_HANDLE, long_value, sizeof(long_value));

  nv_table_unref(tab_clone);
  g_free(space);
  nv_table_unref(tab);
}

Test(nvtable, test_nvtable_realloc_extends_nvtable_size)
{
  NVTable *tab;
  gboolean success;
  guint32 memory_needed;

  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 1024);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, strlen(STATIC_NAME), "value", 5, 0, NULL, &memory_needed);
  cr_assert(success);
  assert_nvtable(tab, STATIC_HANDLE, "value", 5);

  cr_assert(nv_table_realloc(&tab, 2048));
  cr_assert(ge(sz, nv_table_get_available(tab), 2048));
  assert_nvtable(tab, STATIC_HANDLE, "value", 5);

  nv_table_unref(tab);
}

Test(nvtable, test_nvtable_realloc_sets_size_to_nv_table_max_bytes_at_most)
{
  NVTable *tab;
  gboolean success;
  guint32 memory_needed;

  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, NV_TABLE_MAX_BYTES - 8192);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, strlen(STATIC_NAME), "value", 5, 0, NULL, &memory_needed);
  cr_assert(success);
  assert_nvtable(tab, STATIC_HANDLE, "value", 5);

  gsize old_size = tab->size;
  cr_assert(nv_table_realloc(&tab, NV_TABLE_MAX_BYTES));
  cr_assert(gt(sz, tab->size, old_size));
  cr_assert(le(u32, tab->size, NV_TABLE_MAX_BYTES));

  assert_nvtable(tab, STATIC_HANDLE, "value", 5);

  nv_table_unref(tab);
}

Test(nvtable, test_nvtable_realloc_fails_if_new_allocation_fits)
{
  NVTable *tab;
  gboolean success;
  guint32 memory_needed;

  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, NV_TABLE_MAX_BYTES);
  success = nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, strlen(STATIC_NAME), "value", 5, 0, NULL, &memory_needed);
  cr_assert(success);
  assert_nvtable(tab, STATIC_HANDLE, "value", 5);

  cr_assert(not(nv_table_realloc(&tab, 1024)));
  cr_assert(eq(u32, tab->size, NV_TABLE_MAX_BYTES));
  assert_nvtable(tab, STATIC_HANDLE, "value", 5);

  nv_table_unref(tab);
}

Test(nvtable, test_nvtable_realloc_leaves_original_intact_if_there_are_multiple_references)
{
  NVTable *tab_ref1, *tab_ref2;
  gboolean success;
  guint32 memory_needed;
  gsize old_size;

  tab_ref1 = nv_table_new(STATIC_VALUES, STATIC_VALUES, 1024);
  tab_ref2 = nv_table_ref(tab_ref1);

  success = nv_table_add_value(tab_ref1, STATIC_HANDLE, STATIC_NAME, strlen(STATIC_NAME), "value", 5, 0, NULL,
                               &memory_needed);
  cr_assert(success);
  assert_nvtable(tab_ref1, STATIC_HANDLE, "value", 5);
  assert_nvtable(tab_ref2, STATIC_HANDLE, "value", 5);

  old_size = tab_ref1->size;

  cr_assert(nv_table_realloc(&tab_ref2, 2048));
  cr_assert(eq(sz, tab_ref1->size, old_size));
  cr_assert(ge(sz, tab_ref2->size, old_size));
  assert_nvtable(tab_ref1, STATIC_HANDLE, "value", 5);
  assert_nvtable(tab_ref2, STATIC_HANDLE, "value", 5);

  nv_table_unref(tab_ref1);
  nv_table_unref(tab_ref2);
}

Test(nvtable, test_nvtable_unset_values)
{
  NVTable *tab;
  gssize size = 9999;
  const gchar *value;
  gboolean success;
  guint32 memory_needed;

  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 1024);
  value = nv_table_get_value(tab, DYN_HANDLE, &size, NULL);
  cr_assert(zero(ptr, value));
  cr_assert(eq(i64, size, 0));

  size = 1;
  value = nv_table_get_value(tab, DYN_HANDLE, &size, NULL);
  cr_assert(zero(ptr, value));
  cr_assert(eq(i64, size, 0));

  success = nv_table_add_value(tab, DYN_HANDLE, DYN_NAME, strlen(DYN_NAME), "foo", 3, 0, NULL, &memory_needed);
  cr_assert(success);
  size = 1;
  value = nv_table_get_value(tab, DYN_HANDLE, &size, NULL);
  cr_assert(not(zero(ptr, value)));
  cr_assert(eq(mem, ((struct cr_mem)
  {
    .data = value, .size = 3
  }), ((struct cr_mem)
  {
    .data = "foo", .size = 3
  })));
  cr_assert(eq(i64, size, 3));

  nv_table_unset_value(tab, DYN_HANDLE, &memory_needed);
  size = 1;
  value = nv_table_get_value(tab, DYN_HANDLE, &size, NULL);
  cr_assert(zero(ptr, value));
  cr_assert(eq(i64, size, 0));

  nv_table_unref(tab);
}

Test(nvtable, test_nvtable_unset_copies_indirect_references)
{
  NVTable *tab;
  gssize size = 9999;
  const gchar *value;
  const gchar *indirect_nv_name = "indirect-name";
  guint32 memory_needed;

  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 1024);
  nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, strlen(DYN_NAME), "static-foo", 10, 0, NULL, &memory_needed);
  nv_table_add_value_indirect(tab, DYN_HANDLE, indirect_nv_name, strlen(indirect_nv_name),
                              &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 5
  }, 0, NULL, &memory_needed);

  value = nv_table_get_value(tab, DYN_HANDLE, &size, NULL);
  cr_assert(not(zero(ptr, value)));
  cr_assert(eq(int, strncmp(value, "tatic", 5), 0));
  cr_assert(eq(i64, size, 5));

  nv_table_unset_value(tab, STATIC_HANDLE, &memory_needed);

  value = nv_table_get_value(tab, DYN_HANDLE, &size, NULL);
  cr_assert(not(zero(ptr, value)));
  cr_assert(eq(int, strncmp(value, "tatic", 5), 0));
  cr_assert(eq(i64, size, 5));

  nv_table_unref(tab);
}

Test(nvtable, test_nvtable_indirect_references_unset_and_then_set_again_are_present)
{
  NVTable *tab;
  gssize size = 9999;
  const gchar *value;
  const gchar *indirect_nv_name = "indirect-name";
  guint32 memory_needed;

  tab = nv_table_new(STATIC_VALUES, STATIC_VALUES, 1024);
  nv_table_add_value(tab, STATIC_HANDLE, STATIC_NAME, strlen(DYN_NAME), "static-foo", 10, 0, NULL, &memory_needed);
  nv_table_add_value_indirect(tab, DYN_HANDLE, indirect_nv_name, strlen(indirect_nv_name),
                              &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 5
  }, 0, NULL, &memory_needed);

  value = nv_table_get_value(tab, DYN_HANDLE, &size, NULL);
  cr_assert(not(zero(ptr, value)));
  cr_assert(eq(int, strncmp(value, "tatic", 5), 0));
  cr_assert(eq(i64, size, 5));

  nv_table_unset_value(tab, DYN_HANDLE, &memory_needed);

  value = nv_table_get_value(tab, DYN_HANDLE, &size, NULL);
  cr_assert(zero(ptr, value));

  nv_table_add_value_indirect(tab, DYN_HANDLE, indirect_nv_name, strlen(indirect_nv_name),
                              &(NVReferencedSlice)
  {
    STATIC_HANDLE, 2, 4
  }, 0, NULL, &memory_needed);

  value = nv_table_get_value(tab, DYN_HANDLE, &size, NULL);
  cr_assert(not(zero(ptr, value)));
  cr_assert(eq(int, strncmp(value, "atic", 4), 0));
  cr_assert(eq(i64, size, 4));

  nv_table_unref(tab);
}

Test(nvtable, test_nvtable_compact_copies_name_value_pairs)
{
  NVTable *tab1, *tab2;
  gssize size = 9999;
  const gchar *value;
  const gchar *indirect_nv_name = "indirect-name";
  guint32 memory_needed;

  tab1 = nv_table_new(STATIC_VALUES, STATIC_VALUES, 1024);
  nv_table_add_value(tab1, STATIC_HANDLE, STATIC_NAME, strlen(DYN_NAME), "static-foo", 10, 0, NULL, &memory_needed);
  nv_table_add_value(tab1, DYN_HANDLE, DYN_NAME, strlen(DYN_NAME), "dyn-foo", 7, 0, NULL, &memory_needed);
  nv_table_add_value_indirect(tab1, DYN_HANDLE+1, indirect_nv_name, strlen(indirect_nv_name),
                              &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 5
  }, 0, NULL, &memory_needed);

  tab2 = nv_table_compact(tab1);
  nv_table_unref(tab1);

  value = nv_table_get_value(tab2, DYN_HANDLE, &size, NULL);
  cr_assert(not(zero(ptr, value)));
  cr_assert(eq(str, value, "dyn-foo"));
  cr_assert(eq(i64, size, 7));

  value = nv_table_get_value(tab2, STATIC_HANDLE, &size, NULL);
  cr_assert(not(zero(ptr, value)));
  cr_assert(eq(str, value, "static-foo"));
  cr_assert(eq(i64, size, 10));

  value = nv_table_get_value(tab2, DYN_HANDLE+1, &size, NULL);
  cr_assert(not(zero(ptr, value)));
  cr_assert(eq(int, strncmp(value, "tatic", size), 0));
  cr_assert(eq(i64, size, 5));

  nv_table_unref(tab2);
}

Test(nvtable, test_nvtable_compact_skips_unset_values)
{
  NVTable *tab1, *tab2;
  gssize size = 9999;
  const gchar *value;
  const gchar *indirect_nv_name = "indirect-name";
  guint32 memory_needed;

  tab1 = nv_table_new(STATIC_VALUES, STATIC_VALUES, 1024);
  nv_table_add_value(tab1, STATIC_HANDLE, STATIC_NAME, strlen(DYN_NAME), "static-foo", 10, 0, NULL, &memory_needed);
  nv_table_add_value(tab1, DYN_HANDLE, DYN_NAME, strlen(DYN_NAME), "dyn-foo", 7, 0, NULL, &memory_needed);
  nv_table_add_value_indirect(tab1, DYN_HANDLE+1, indirect_nv_name, strlen(indirect_nv_name),
                              &(NVReferencedSlice)
  {
    STATIC_HANDLE, 1, 5
  }, 0, NULL, &memory_needed);
  nv_table_unset_value(tab1, DYN_HANDLE, &memory_needed);

  /* this should get rid off the unset value, thus used should be smaller */
  tab2 = nv_table_compact(tab1);
  cr_assert(lt(u32, tab2->used, tab1->used));

  nv_table_unref(tab1);

  value = nv_table_get_value(tab2, DYN_HANDLE, &size, NULL);
  cr_assert(zero(ptr, value));
  cr_assert(eq(i64, size, 0));

  value = nv_table_get_value(tab2, STATIC_HANDLE, &size, NULL);
  cr_assert(not(zero(ptr, value)));
  cr_assert(eq(str, value, "static-foo"));
  cr_assert(eq(i64, size, 10));

  value = nv_table_get_value(tab2, DYN_HANDLE+1, &size, NULL);
  cr_assert(not(zero(ptr, value)));
  cr_assert(eq(int, strncmp(value, "tatic", size), 0));
  cr_assert(eq(i64, size, 5));

  nv_table_unref(tab2);
}

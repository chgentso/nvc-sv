//
//  Copyright (C) 2026  Christos Gentsos
//
//  This program is free software: you can redistribute it and/or modify
//  it under the terms of the GNU General Public License as published by
//  the Free Software Foundation, either version 3 of the License, or
//  (at your option) any later version.
//
//  This program is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
//  You should have received a copy of the GNU General Public License
//  along with this program.  If not, see <http://www.gnu.org/licenses/>.
//

#include "vpi_test.h"

#include <string.h>

static void check_str_bytes(const char *path, const unsigned char *expect,
                            size_t expect_len)
{
   vpiHandle h = vpi_test_lookup(path);
   s_vpi_value v = { .format = vpiStringVal };
   vpi_get_value(h, &v);
   check_error();

   const char *s = (const char *)v.value.str;
   const size_t got_len = strlen(s);
   if (got_len != expect_len || memcmp(s, expect, expect_len) != 0)
      vpi_test_fail(__FILE__, __LINE__,
                    "%s: vpiStringVal len=%zu (expected %zu)",
                    path, got_len, expect_len);
}

static PLI_INT32 start_of_sim(p_cb_data cb)
{
   (void)cb;

   vpiHandle top = vpi_test_lookup("r20320_vpi");

   // vpiStringVal formatting across non-multiple-of-8 widths
   const unsigned char e1[]  = { 0x01 };
   const unsigned char e5[]  = { 0x1f };
   const unsigned char e7[]  = { 0x7a };
   const unsigned char e8[]  = { 0x41 };
   const unsigned char e9[]  = { 0x01, 0xab };
   const unsigned char e12[] = { 0x0a, 0xbc };
   const unsigned char es12[] = { 0x0f, 0xff };
   const unsigned char e16[] = { 0x12, 0x34 };
   const unsigned char e17[] = { 0x01, 0xab, 0xcd };
   const unsigned char e24[] = { 0x12, 0x34, 0x56 };
   const unsigned char e25[] = { 0x01, 0xab, 0xcd, 0xef };
   const unsigned char e33[] = { 0x01, 0x23, 0x45, 0x67, 0x89 };
   const unsigned char e65[] = { 0x01, 0x11, 0x22, 0x33, 0x44,
                                 0x55, 0x66, 0x77, 0x88 };

   check_str_bytes("r20320_vpi.v1",  e1,  sizeof(e1));
   check_str_bytes("r20320_vpi.v5",  e5,  sizeof(e5));
   check_str_bytes("r20320_vpi.v7",  e7,  sizeof(e7));
   check_str_bytes("r20320_vpi.v8",  e8,  sizeof(e8));
   check_str_bytes("r20320_vpi.v9",  e9,  sizeof(e9));
   check_str_bytes("r20320_vpi.v12", e12, sizeof(e12));
   check_str_bytes("r20320_vpi.vs12", es12, sizeof(es12));
   check_str_bytes("r20320_vpi.v16", e16, sizeof(e16));
   check_str_bytes("r20320_vpi.v17", e17, sizeof(e17));
   check_str_bytes("r20320_vpi.v24", e24, sizeof(e24));
   check_str_bytes("r20320_vpi.v25", e25, sizeof(e25));
   check_str_bytes("r20320_vpi.v33", e33, sizeof(e33));
   check_str_bytes("r20320_vpi.v65", e65, sizeof(e65));

   // NULL and empty-name lookups must not crash
   s_vpi_error_info ei;
   fail_unless(vpi_handle_by_name(NULL, NULL) == NULL);
   fail_unless(vpi_chk_error(&ei) == vpiError);

   fail_unless(vpi_handle_by_name(NULL, top) == NULL);
   fail_unless(vpi_chk_error(&ei) == vpiError);

   fail_unless(vpi_handle_by_name((PLI_BYTE8 *)"", NULL) == NULL);
   check_error();

   fail_unless(vpi_handle_by_name((PLI_BYTE8 *)"", top) == NULL);
   check_error();

   fail_unless(vpi_handle_by_multi_index(top, 1, NULL) == NULL);
   fail_unless(vpi_chk_error(&ei) == vpiError);

   return 0;
}

static PLI_INT32 end_of_sim(p_cb_data cb)
{
   (void)cb;
   vpi_test_pass();
   return 0;
}

void r20320_vpi_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, start_of_sim, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, end_of_sim, 0, NULL);
}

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

#include "vhpi_test.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static vhpiHandleT sig_arr;
static vhpiHandleT sig_arr2;
static vhpiHandleT sig_str;

static void set_int(const vhpiCbDataT *cb)
{
   vhpiHandleT it = VHPI_CHECK(vhpi_iterator(vhpiParamDecls, cb->obj));
   vhpiHandleT p = VHPI_CHECK(vhpi_scan(it));
   vhpi_release_handle(it);

   char buf[8] = "123";
   vhpiValueT val = {
      .format    = vhpiStrVal,
      .bufSize   = 4,
      .value.str = (vhpiCharT *)buf,
   };
   fail_unless(VHPI_CHECK(vhpi_put_value(p, &val, vhpiDepositPropagate)) == 0);
   vhpi_release_handle(p);
}

static void set_neg_int(const vhpiCbDataT *cb)
{
   vhpiHandleT it = VHPI_CHECK(vhpi_iterator(vhpiParamDecls, cb->obj));
   vhpiHandleT p = VHPI_CHECK(vhpi_scan(it));
   vhpi_release_handle(it);

   char buf[8] = "-456";
   vhpiValueT val = {
      .format    = vhpiStrVal,
      .bufSize   = 5,
      .value.str = (vhpiCharT *)buf,
   };
   fail_unless(VHPI_CHECK(vhpi_put_value(p, &val, vhpiDepositPropagate)) == 0);
   vhpi_release_handle(p);
}

static void set_bit(const vhpiCbDataT *cb)
{
   vhpiHandleT it = VHPI_CHECK(vhpi_iterator(vhpiParamDecls, cb->obj));
   vhpiHandleT p = VHPI_CHECK(vhpi_scan(it));
   vhpi_release_handle(it);

   char buf[4] = "1";
   vhpiValueT val = {
      .format    = vhpiBinStrVal,
      .bufSize   = 2,
      .value.str = (vhpiCharT *)buf,
   };
   fail_unless(VHPI_CHECK(vhpi_put_value(p, &val, vhpiDepositPropagate)) == 0);
   vhpi_release_handle(p);
}

static void set_bad_len(const vhpiCbDataT *cb)
{
   vhpiHandleT it = VHPI_CHECK(vhpi_iterator(vhpiParamDecls, cb->obj));
   vhpiHandleT p = VHPI_CHECK(vhpi_scan(it));
   vhpi_release_handle(it);

   char buf[4] = "10";
   vhpiValueT val = {
      .format    = vhpiBinStrVal,
      .bufSize   = 3,
      .value.str = (vhpiCharT *)buf,
   };
   fail_unless(vhpi_put_value(p, &val, vhpiDepositPropagate) == 1);
   vhpiErrorInfoT info;
   fail_unless(vhpi_check_error(&info) == vhpiError);
   vhpi_release_handle(p);
}

static void set_bad_arr(const vhpiCbDataT *cb)
{
   vhpiHandleT it = VHPI_CHECK(vhpi_iterator(vhpiParamDecls, cb->obj));
   vhpiHandleT p = VHPI_CHECK(vhpi_scan(it));
   vhpi_release_handle(it);

   vhpiEnumT lvec[8] = { 2, 3, 2, 3, 2, 3, 2, 3 };
   vhpiValueT val = {
      .format       = vhpiLogicVecVal,
      .bufSize      = sizeof(lvec),
      .value.enumvs = lvec,
   };
   fail_unless(vhpi_put_value(p, &val, vhpiDepositPropagate) == 1);
   vhpiErrorInfoT info;
   fail_unless(vhpi_check_error(&info) == vhpiError);

   vhpiValueT null_val = {
      .format          = vhpiLongIntVecVal,
      .bufSize         = 8 * sizeof(vhpiLongIntT),
      .value.longintgs = NULL,
   };
   fail_unless(vhpi_put_value(p, &null_val, vhpiDepositPropagate) == 1);
   fail_unless(vhpi_check_error(&info) == vhpiError);

   vhpi_release_handle(p);
}

static void get_bit(const vhpiCbDataT *cb)
{
   char buf[4] = "1";
   vhpiValueT val = {
      .format    = vhpiBinStrVal,
      .bufSize   = 2,
      .value.str = (vhpiCharT *)buf,
   };
   fail_unless(VHPI_CHECK(vhpi_put_value(cb->obj, &val,
                                         vhpiDepositPropagate)) == 0);
}

static void check_after_delay(const vhpiCbDataT *cb)
{
   (void)cb;

   vhpiLongIntT got[8];
   vhpiValueT v = {
      .format          = vhpiLongIntVecVal,
      .bufSize         = sizeof(got),
      .value.longintgs = got,
   };
   fail_unless(VHPI_CHECK(vhpi_get_value(sig_arr, &v)) == 0);
   fail_unless(v.numElems == 8);
   for (int i = 0; i < 8; i++)
      fail_unless(got[i] == (i % 2 ? -(i + 10) : (i + 10)));

   vhpiValueT v2 = {
      .format          = vhpiLongIntVecVal,
      .bufSize         = sizeof(got),
      .value.longintgs = got,
   };
   fail_unless(VHPI_CHECK(vhpi_get_value(sig_arr2, &v2)) == 0);
   fail_unless(v2.numElems == 8);
   for (int i = 0; i < 8; i++) {
      const int64_t exp = (i % 2)
         ? -((INT64_C(1) << 42) + i)
         :  ((INT64_C(1) << 42) + i);
      fail_unless(got[i] == exp);
   }

   // vhpiObjTypeVal on 64-bit integer array must return full 64-bit values
   vhpiLongIntT got_obj[8] = { 0 };
   vhpiValueT v2_obj = {
      .format          = vhpiObjTypeVal,
      .bufSize         = sizeof(got_obj),
      .value.longintgs = got_obj,
   };
   fail_unless(VHPI_CHECK(vhpi_get_value(sig_arr2, &v2_obj)) == 0);
   fail_unless(v2_obj.format == vhpiLongIntVecVal);
   fail_unless(v2_obj.numElems == 8);
   for (int i = 0; i < 8; i++) {
      const int64_t exp = (i % 2)
         ? -((INT64_C(1) << 42) + i)
         :  ((INT64_C(1) << 42) + i);
      fail_unless(got_obj[i] == exp);
   }

   char sgot[8] = { 0 };
   vhpiValueT sv = {
      .format    = vhpiStrVal,
      .bufSize   = sizeof(sgot),
      .value.str = (vhpiCharT *)sgot,
   };
   fail_unless(VHPI_CHECK(vhpi_get_value(sig_str, &sv)) == 0);
   fail_unless(strcmp(sgot, "abcd") == 0);

   vhpi_release_handle(sig_arr);
   vhpi_release_handle(sig_arr2);
   vhpi_release_handle(sig_str);
}

static void start_of_sim(const vhpiCbDataT *cb)
{
   (void)cb;

   vhpiHandleT root = VHPI_CHECK(vhpi_handle(vhpiRootInst, NULL));
   fail_if(root == NULL);

   // R21-8 / R2-2 P1-1: NULL, empty, and separator-only names must error cleanly
   vhpiErrorInfoT info;
   const char *bad_names[] = { NULL, "", ".", ":", "::", "..." };
   for (size_t i = 0; i < sizeof(bad_names) / sizeof(bad_names[0]); i++) {
      fail_unless(vhpi_handle_by_name(bad_names[i], NULL) == NULL);
      fail_unless(vhpi_check_error(&info) == vhpiError);
      fail_unless(vhpi_handle_by_name(bad_names[i], root) == NULL);
      fail_unless(vhpi_check_error(&info) == vhpiError);
   }

   fail_unless(vhpi_handle_by_index(vhpiSigDecls, root, -1) == NULL);
   fail_unless(vhpi_check_error(&info) == vhpiError);

   // R21-5: 64-bit integer signals must not be truncated to 32 bits
   vhpiHandleT s_big = VHPI_CHECK(vhpi_handle_by_name("big", root));
   vhpiHandleT s_neg = VHPI_CHECK(vhpi_handle_by_name("negbig", root));
   vhpiHandleT s_i32 = VHPI_CHECK(vhpi_handle_by_name("i32", root));

   const int64_t exp_big = (INT64_C(1) << 40) + 7;
   const int64_t exp_neg = -((INT64_C(1) << 40) + 9);

   vhpiValueT lv = { .format = vhpiLongIntVal };
   fail_unless(VHPI_CHECK(vhpi_get_value(s_big, &lv)) == 0);
   fail_unless(lv.value.longintg == exp_big);

   vhpiValueT ov = { .format = vhpiObjTypeVal };
   fail_unless(VHPI_CHECK(vhpi_get_value(s_big, &ov)) == 0);
   fail_unless(ov.format == vhpiLongIntVal);
   fail_unless(ov.value.longintg == exp_big);

   vhpiValueT nv = { .format = vhpiLongIntVal };
   fail_unless(VHPI_CHECK(vhpi_get_value(s_neg, &nv)) == 0);
   fail_unless(nv.value.longintg == exp_neg);

   vhpiValueT iv = { .format = vhpiObjTypeVal };
   fail_unless(VHPI_CHECK(vhpi_get_value(s_i32, &iv)) == 0);
   fail_unless(iv.format == vhpiIntVal);
   fail_unless(iv.value.intg == 42);

   // Unsigned 32-bit integer range (0 to 4294967295) must use vhpiLongIntVal /
   // vhpiLongIntVecVal so values > INT32_MAX are not sign-corrupted, while
   // natural remains vhpiIntVal.
   vhpiHandleT s_nat = VHPI_CHECK(vhpi_handle_by_name("nat", root));
   vhpiValueT natv = { .format = vhpiObjTypeVal };
   fail_unless(VHPI_CHECK(vhpi_get_value(s_nat, &natv)) == 0);
   fail_unless(natv.format == vhpiIntVal);
   fail_unless(natv.value.intg == 7);
   vhpi_release_handle(s_nat);

   vhpiHandleT s_u32 = VHPI_CHECK(vhpi_handle_by_name("u32s", root));
   vhpiValueT u32v = { .format = vhpiObjTypeVal };
   fail_unless(VHPI_CHECK(vhpi_get_value(s_u32, &u32v)) == 0);
   fail_unless(u32v.format == vhpiLongIntVal);
   fail_unless(u32v.value.longintg == INT64_C(3000000000));
   vhpi_release_handle(s_u32);

   vhpiHandleT s_u32a = VHPI_CHECK(vhpi_handle_by_name("u32a", root));
   vhpiLongIntT u32_got[4] = { 0 };
   vhpiValueT u32av = {
      .format          = vhpiObjTypeVal,
      .bufSize         = sizeof(u32_got),
      .value.longintgs = u32_got,
   };
   fail_unless(VHPI_CHECK(vhpi_get_value(s_u32a, &u32av)) == 0);
   fail_unless(u32av.format == vhpiLongIntVecVal);
   fail_unless(u32av.numElems == 4);
   for (int i = 0; i < 4; i++)
      fail_unless(u32_got[i] == INT64_C(3000000000) + i);
   vhpi_release_handle(s_u32a);

   // Short NUL-terminated string with large bufSize must not over-read
   sig_str = VHPI_CHECK(vhpi_handle_by_name("sstr", root));
   char *tight_s = malloc(5);
   fail_if(tight_s == NULL);
   memcpy(tight_s, "abcd", 5);
   vhpiValueT psv = {
      .format    = vhpiStrVal,
      .bufSize   = 64,
      .value.str = (vhpiCharT *)tight_s,
   };
   fail_unless(VHPI_CHECK(vhpi_put_value(sig_str, &psv,
                                         vhpiDepositPropagate)) == 0);
   free(tight_s);

   vhpi_release_handle(s_big);
   vhpi_release_handle(s_neg);
   vhpi_release_handle(s_i32);

   // R21-2: vhpiIntVecVal and vhpiLongIntVecVal put on 64-bit integer arrays
   sig_arr = VHPI_CHECK(vhpi_handle_by_name("arr", root));
   vhpiIntT vals[8];
   for (int i = 0; i < 8; i++)
      vals[i] = (i % 2) ? -(i + 10) : (i + 10);
   vhpiValueT pv = {
      .format      = vhpiIntVecVal,
      .bufSize     = sizeof(vals),
      .value.intgs = vals,
   };
   fail_unless(VHPI_CHECK(vhpi_put_value(sig_arr, &pv,
                                         vhpiDepositPropagate)) == 0);

   sig_arr2 = VHPI_CHECK(vhpi_handle_by_name("arr2", root));
   vhpiLongIntT lvals[8];
   for (int i = 0; i < 8; i++)
      lvals[i] = (i % 2)
         ? -((INT64_C(1) << 42) + i)
         :  ((INT64_C(1) << 42) + i);
   vhpiValueT plv = {
      .format          = vhpiLongIntVecVal,
      .bufSize         = sizeof(lvals),
      .value.longintgs = lvals,
   };
   fail_unless(VHPI_CHECK(vhpi_put_value(sig_arr2, &plv,
                                         vhpiDepositPropagate)) == 0);

   // Incompatible narrow vector format on 64-bit integer array signal
   vhpiEnumT bad_lvec[8] = { 2, 3, 2, 3, 2, 3, 2, 3 };
   vhpiValueT bad_lv = {
      .format       = vhpiLogicVecVal,
      .bufSize      = sizeof(bad_lvec),
      .value.enumvs = bad_lvec,
   };
   fail_unless(vhpi_put_value(sig_arr2, &bad_lv, vhpiDepositPropagate) == 1);
   fail_unless(vhpi_check_error(&info) == vhpiError);

   // NULL vector pointer with non-zero bufSize must error cleanly
   vhpiValueT null_iv = {
      .format      = vhpiIntVecVal,
      .bufSize     = 8 * sizeof(vhpiIntT),
      .value.intgs = NULL,
   };
   fail_unless(vhpi_put_value(sig_arr2, &null_iv, vhpiDepositPropagate) == 1);
   fail_unless(vhpi_check_error(&info) == vhpiError);

   vhpiValueT null_lv = {
      .format          = vhpiLongIntVecVal,
      .bufSize         = 8 * sizeof(vhpiLongIntT),
      .value.longintgs = NULL,
   };
   fail_unless(vhpi_put_value(sig_arr2, &null_lv, vhpiDepositPropagate) == 1);
   fail_unless(vhpi_check_error(&info) == vhpiError);

   // Oversized bufSize (> INT_MAX elements) must error cleanly without truncation/OOM
   vhpiValueT huge_iv = {
      .format      = vhpiIntVecVal,
      .bufSize     = ((size_t)INT_MAX + 1) * sizeof(vhpiIntT),
      .value.intgs = vals,
   };
   fail_unless(vhpi_put_value(sig_arr2, &huge_iv, vhpiDepositPropagate) == 1);
   fail_unless(vhpi_check_error(&info) == vhpiError);

   static vhpiTimeT delay = { .low = 1000000 };
   vhpiCbDataT dcb = {
      .reason = vhpiCbAfterDelay,
      .cb_rtn = check_after_delay,
      .time   = &delay,
   };
   VHPI_CHECK(vhpi_register_cb(&dcb, 0));

   vhpi_release_handle(root);
}

void r20320_vhpi_startup(void)
{
   vhpiForeignDataT f1 = {
      .kind = vhpiProcF, .libraryName = "lib",
      .modelName = "r20320_set_int", .execf = set_int,
   };
   vhpiForeignDataT f2 = {
      .kind = vhpiProcF, .libraryName = "lib",
      .modelName = "r20320_set_neg_int", .execf = set_neg_int,
   };
   vhpiForeignDataT f3 = {
      .kind = vhpiProcF, .libraryName = "lib",
      .modelName = "r20320_set_bit", .execf = set_bit,
   };
   vhpiForeignDataT f4 = {
      .kind = vhpiProcF, .libraryName = "lib",
      .modelName = "r20320_set_bad_len", .execf = set_bad_len,
   };
   vhpiForeignDataT f5 = {
      .kind = vhpiFuncF, .libraryName = "lib",
      .modelName = "r20320_get_bit", .execf = get_bit,
   };
   vhpiForeignDataT f6 = {
      .kind = vhpiProcF, .libraryName = "lib",
      .modelName = "r20320_set_bad_arr", .execf = set_bad_arr,
   };
   VHPI_CHECK(vhpi_register_foreignf(&f1));
   VHPI_CHECK(vhpi_register_foreignf(&f2));
   VHPI_CHECK(vhpi_register_foreignf(&f3));
   VHPI_CHECK(vhpi_register_foreignf(&f4));
   VHPI_CHECK(vhpi_register_foreignf(&f5));
   VHPI_CHECK(vhpi_register_foreignf(&f6));

   vhpiCbDataT cb = {
      .reason = vhpiCbStartOfSimulation,
      .cb_rtn = start_of_sim,
   };
   VHPI_CHECK(vhpi_register_cb(&cb, 0));
}

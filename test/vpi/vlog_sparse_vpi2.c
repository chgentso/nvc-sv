#include "vpi_test.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static void check_hex(vpiHandle h, const char *expect)
{
   s_vpi_value val = { .format = vpiHexStrVal };
   vpi_get_value(h, &val);
   check_error();
   check_string(val.value.str, expect);
}

static void put_hex(vpiHandle h, const char *str)
{
   s_vpi_value val = {
      .format    = vpiHexStrVal,
      .value.str = (PLI_BYTE8 *)str,
   };
   vpi_put_value(h, &val, NULL, vpiNoDelay);
   check_error();
}

static PLI_INT32 at_5(p_cb_data cb)
{
   (void)cb;

   vpiHandle m2d  = vpi_test_lookup("vlog_sparse_vpi2.m2d");
   vpiHandle w128 = vpi_test_lookup("vlog_sparse_vpi2.w128");
   vpiHandle b256 = vpi_test_lookup("vlog_sparse_vpi2.b256");
   vpiHandle rmem = vpi_test_lookup("vlog_sparse_vpi2.rmem");

   // 1. Multi-D sparse array sizing and element get/put
   check_int(vpi_get(vpiSize, m2d), 1024);
   vpiHandle row5 = vpi_handle_by_index(m2d, 5);
   check_error();
   check_int(vpi_get(vpiSize, row5), 65536);

   vpiHandle e5_100 = vpi_handle_by_index(row5, 100);
   check_error();
   check_hex(e5_100, "3c");

   vpiHandle e5_101 = vpi_handle_by_index(row5, 101);
   check_error();
   check_hex(e5_101, "xx");

   vpiHandle row7 = vpi_handle_by_index(m2d, 7);
   check_error();
   vpiHandle e7_200 = vpi_handle_by_index(row7, 200);
   check_error();
   put_hex(e7_200, "a5");
   check_hex(e7_200, "a5");

   vpi_release_handle(e7_200);
   vpi_release_handle(row7);
   vpi_release_handle(e5_101);
   vpi_release_handle(e5_100);
   vpi_release_handle(row5);

   // 2. Wide 128-bit 4-state sparse array get/put
   vpiHandle w1 = vpi_handle_by_index(w128, 1);
   check_error();
   check_hex(w1, "0123456789abcdeffedcba9876543210");
   vpiHandle w2 = vpi_handle_by_index(w128, 2);
   check_error();
   check_hex(w2, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx");
   vpiHandle w4 = vpi_handle_by_index(w128, 4);
   check_error();
   put_hex(w4, "cafebabedeadbeef0011223344556677");
   check_hex(w4, "cafebabedeadbeef0011223344556677");
   vpi_release_handle(w4);
   vpi_release_handle(w2);
   vpi_release_handle(w1);

   // 3. Wide 256-bit 2-state sparse array get/put
   vpiHandle b2 = vpi_handle_by_index(b256, 2);
   check_error();
   check_hex(b2,
             "11223344556677881122334455667788"
             "11223344556677881122334455667788");
   vpiHandle b3 = vpi_handle_by_index(b256, 3);
   check_error();
   check_hex(b3,
             "00000000000000000000000000000000"
             "00000000000000000000000000000000");
   vpiHandle b5 = vpi_handle_by_index(b256, 5);
   check_error();
   put_hex(b5,
           "0f0e0d0c0b0a09081716151413121110"
           "27262524232221203736353433323130");
   check_hex(b5,
             "0f0e0d0c0b0a09081716151413121110"
             "27262524232221203736353433323130");
   vpi_release_handle(b5);
   vpi_release_handle(b3);
   vpi_release_handle(b2);

   // 4. Real sparse array get/put
   vpiHandle r3 = vpi_handle_by_index(rmem, 3);
   check_error();
   s_vpi_value rval = { .format = vpiRealVal };
   vpi_get_value(r3, &rval);
   check_error();
   if (fabs(rval.value.real - 2.75) > 1e-12)
      vpi_test_fail(__FILE__, __LINE__, "expected 2.75, got %g",
                    rval.value.real);

   vpiHandle r9 = vpi_handle_by_index(rmem, 9);
   check_error();
   vpi_get_value(r9, &rval);
   check_error();
   if (rval.value.real != 0.0)
      vpi_test_fail(__FILE__, __LINE__, "expected 0.0, got %g",
                    rval.value.real);

   vpiHandle r6 = vpi_handle_by_index(rmem, 6);
   check_error();
   rval.format = vpiRealVal;
   rval.value.real = -12.5;
   vpi_put_value(r6, &rval, NULL, vpiNoDelay);
   check_error();
   vpi_get_value(r6, &rval);
   check_error();
   if (fabs(rval.value.real - (-12.5)) > 1e-12)
      vpi_test_fail(__FILE__, __LINE__, "expected -12.5, got %g",
                    rval.value.real);

   vpi_release_handle(r6);
   vpi_release_handle(r9);
   vpi_release_handle(r3);

   vpi_release_handle(rmem);
   vpi_release_handle(b256);
   vpi_release_handle(w128);
   vpi_release_handle(m2d);
   return 0;
}

static PLI_INT32 on_start(p_cb_data cb)
{
   (void)cb;
   vpi_test_cb(cbAfterDelay, at_5, 5, NULL);
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb)
{
   (void)cb;
   vpi_test_pass();
   return 0;
}

void vlog_sparse_vpi2_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, on_start, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, on_end, 0, NULL);
}

#include "vpi_test.h"

static vpiHandle h_a, h_b, h_c, h_w1, h_w2;

static void check_all(const char *expect)
{
   s_vpi_value v = { .format = vpiBinStrVal };
   vpi_get_value(h_a, &v);  check_string(v.value.str, expect);
   vpi_get_value(h_b, &v);  check_string(v.value.str, expect);
   vpi_get_value(h_c, &v);  check_string(v.value.str, expect);
   vpi_get_value(h_w1, &v); check_string(v.value.str, expect);
   vpi_get_value(h_w2, &v); check_string(v.value.str, expect);
}

static PLI_INT32 check_cb(p_cb_data cb)
{
   s_vpi_value v = { .format = vpiIntVal };
   switch ((intptr_t)cb->user_data) {
   case 1: check_all("1010"); break;
   case 2: check_all("0101"); break;
   case 3: check_all("1111"); break;
   case 4: check_all("0101"); break;
   case 5: check_all("zzzz"); break;
   case 6:
      v.value.integer = 0xC;
      vpi_put_value(h_b, &v, NULL, vpiNoDelay);
      check_all("1100");
      break;
   case 7:
      check_all("1100");
      v.value.integer = 0x3;
      vpi_put_value(h_a, &v, NULL, vpiForceFlag);
      check_all("0011");
      break;
   case 8:
      v.value.integer = 0xA;
      vpi_put_value(h_c, &v, NULL, vpiNoDelay);
      check_all("0011");
      break;
   case 9:
      check_all("0011");
      vpi_put_value(h_b, &v, NULL, vpiReleaseFlag);
      check_all("zzzz");
      break;
   }
   return 0;
}

static PLI_INT32 end_of_sim(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

static PLI_INT32 start_of_sim(p_cb_data cb)
{
   h_a  = vpi_test_lookup("vpi_alias1.a");
   h_b  = vpi_test_lookup("vpi_alias1.b");
   h_c  = vpi_test_lookup("vpi_alias1.c");
   h_w1 = vpi_test_lookup("vpi_alias1.u1.w");
   h_w2 = vpi_test_lookup("vpi_alias1.u2.w");

   vpi_test_cb(cbAfterDelay, check_cb, 2, (void *)1);
   vpi_test_cb(cbAfterDelay, check_cb, 4, (void *)2);
   vpi_test_cb(cbAfterDelay, check_cb, 6, (void *)3);
   vpi_test_cb(cbAfterDelay, check_cb, 8, (void *)4);
   vpi_test_cb(cbAfterDelay, check_cb, 10, (void *)5);
   vpi_test_cb(cbAfterDelay, check_cb, 11, (void *)6);
   vpi_test_cb(cbAfterDelay, check_cb, 12, (void *)7);
   vpi_test_cb(cbAfterDelay, check_cb, 13, (void *)8);
   vpi_test_cb(cbAfterDelay, check_cb, 14, (void *)9);
   return 0;
}

void vpi_alias1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, start_of_sim, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, end_of_sim, 0, NULL);
}

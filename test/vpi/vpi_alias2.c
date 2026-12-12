#include "vpi_test.h"

static vpiHandle h_a, h_b, h_x, h_y, h_z;

static void check_val(vpiHandle h, const char *expect)
{
   s_vpi_value v = { .format = vpiBinStrVal };
   vpi_get_value(h, &v);
   check_string(v.value.str, expect);
}

static PLI_INT32 check_cb(p_cb_data cb)
{
   switch ((intptr_t)cb->user_data) {
   case 1:
      check_val(h_a, "10100101");
      check_val(h_b, "01010011");
      check_val(h_x, "11");
      check_val(h_y, "00");
      check_val(h_z, "1001");
      break;
   case 2:
      check_val(h_a, "10101001");
      check_val(h_b, "10010011");
      check_val(h_x, "01");
      check_val(h_y, "10");
      break;
   case 3:
      check_val(h_a, "10101111");
      check_val(h_b, "11110011");
      break;
   case 4:
      check_val(h_a, "10101001");
      check_val(h_b, "10010011");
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
   h_a = vpi_test_lookup("vpi_alias2.a");
   h_b = vpi_test_lookup("vpi_alias2.b");
   h_x = vpi_test_lookup("vpi_alias2.u.x");
   h_y = vpi_test_lookup("vpi_alias2.u.y");
   h_z = vpi_test_lookup("vpi_alias2.u.z");

   vpi_test_cb(cbAfterDelay, check_cb, 1, (void *)1);
   vpi_test_cb(cbAfterDelay, check_cb, 3, (void *)2);
   vpi_test_cb(cbAfterDelay, check_cb, 5, (void *)3);
   vpi_test_cb(cbAfterDelay, check_cb, 7, (void *)4);
   return 0;
}

void vpi_alias2_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, start_of_sim, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, end_of_sim, 0, NULL);
}

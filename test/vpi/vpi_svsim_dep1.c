#include "vpi_test.h"

#include <stdio.h>

// Deposits with vpiInertialDelay into a memory and a vector that
// flip-flop cones write

static void put(vpiHandle h, int value)
{
   s_vpi_value v = { .format = vpiIntVal, .value.integer = value };
   s_vpi_time t = { .type = vpiSimTime };
   vpi_put_value(h, &v, &t, vpiInertialDelay);
   check_error();
}

static void show(vpiHandle h, const char *name)
{
   s_vpi_value v = { .format = vpiHexStrVal };
   vpi_get_value(h, &v);
   check_error();
   vpi_printf("%u: %s=%s\n", (unsigned)vpi_test_now(), name, v.value.str);
}

static PLI_INT32 at_15(p_cb_data cb)
{
   vpiHandle arr = vpi_test_lookup("vpi_svsim_dep1.u.arr");
   for (int i = 4; i <= 7; i++) {
      char name[16];
      snprintf(name, sizeof(name), "arr[%d]", i);
      show(vpi_handle_by_index(arr, i), name);
   }
   show(vpi_test_lookup("vpi_svsim_dep1.u.r"), "r");
   show(vpi_test_lookup("vpi_svsim_dep1.q"), "q");
   return 0;
}

static PLI_INT32 at_10(p_cb_data cb)
{
   vpiHandle arr = vpi_test_lookup("vpi_svsim_dep1.u.arr");
   for (int i = 4; i <= 7; i++)
      put(vpi_handle_by_index(arr, i), 0x10 * i + 1);
   put(vpi_test_lookup("vpi_svsim_dep1.u.r"), 0x5a);
   vpi_test_cb(cbAfterDelay, at_15, 5, NULL);
   return 0;
}

static PLI_INT32 on_start(p_cb_data cb)
{
   vpi_test_cb(cbAfterDelay, at_10, 10, NULL);
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

void vpi_svsim_dep1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, on_start, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, on_end, 0, NULL);
}

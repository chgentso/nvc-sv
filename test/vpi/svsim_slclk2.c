#include "vpi_test.h"

#include <stdio.h>

// Clock bits through slice links seen from VPI (svsim_slclk2.sv)

static vpiHandle clk_of(int i)
{
   char name[64];
   snprintf(name, sizeof(name), "svsim_slclk2.u[%d].s.clk", i);
   return vpi_test_lookup(name);
}

static void show(int i)
{
   s_vpi_value v = { .format = vpiBinStrVal };
   vpi_get_value(clk_of(i), &v);
   check_error();
   vpi_printf("%u: u%d.clk=%s\n", (unsigned)vpi_test_now(), i, v.value.str);
}

static void put(int i, int value)
{
   s_vpi_value v = { .format = vpiIntVal, .value.integer = value };
   vpi_put_value(clk_of(i), &v, NULL, vpiNoDelay);
   check_error();
}

static void put_flags(int i, int value, PLI_INT32 flags, unsigned delay)
{
   s_vpi_value v = { .format = vpiIntVal, .value.integer = value };
   s_vpi_time t = { .type = vpiSimTime, .low = delay };
   vpi_put_value(clk_of(i), &v, &t, flags);
   check_error();
}

static PLI_INT32 on_change(p_cb_data cb)
{
   vpi_printf("%u: change u2.clk=%d\n", (unsigned)vpi_test_now(),
              cb->value->value.integer);
   return 0;
}

static PLI_INT32 at_12(p_cb_data cb)
{
   static s_vpi_time t = { .type = vpiSimTime };
   static s_vpi_value v = { .format = vpiIntVal };
   s_cb_data cbd = {
      .reason = cbValueChange,
      .cb_rtn = on_change,
      .obj    = clk_of(2),
      .time   = &t,
      .value  = &v,
   };
   check_handle(vpi_register_cb(&cbd));
   show(1);
   show(5);
   return 0;
}

static PLI_INT32 at_23(p_cb_data cb)
{
   put(3, 1);
   show(3);
   return 0;
}

static PLI_INT32 at_44(p_cb_data cb)
{
   put_flags(5, 1, vpiForceFlag, 0);
   show(5);
   show(4);
   return 0;
}

static PLI_INT32 at_57(p_cb_data cb)
{
   put_flags(5, 0, vpiReleaseFlag, 0);
   show(5);
   return 0;
}

static PLI_INT32 at_62(p_cb_data cb)
{
   put_flags(6, 1, vpiTransportDelay, 2);
   show(6);
   return 0;
}

static PLI_INT32 at_88(p_cb_data cb)
{
   put(7, 1);
   show(7);
   show(0);
   return 0;
}

static PLI_INT32 on_start(p_cb_data cb)
{
   vpi_test_cb(cbAfterDelay, at_12, 12, NULL);
   vpi_test_cb(cbAfterDelay, at_23, 23, NULL);
   vpi_test_cb(cbAfterDelay, at_44, 44, NULL);
   vpi_test_cb(cbAfterDelay, at_57, 57, NULL);
   vpi_test_cb(cbAfterDelay, at_62, 62, NULL);
   vpi_test_cb(cbAfterDelay, at_88, 88, NULL);
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

void svsim_slclk2_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, on_start, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, on_end, 0, NULL);
}

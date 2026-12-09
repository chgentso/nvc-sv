#include "vpi_test.h"

#include <stdio.h>

// A put with an inertial or transport delay of zero from a read-write
// callback on an undriven net, as a testbench library does for every
// write: the library then registers the callback that waits for the change,
// which must still run

static void show(const char *what, p_cb_data cb)
{
   s_vpi_time t = { .type = vpiSimTime };
   vpi_get_time(NULL, &t);
   vpi_printf("%u: %s=%d\n", t.low, what, (int)cb->value->value.integer);
}

static PLI_INT32 on_clk(p_cb_data cb) { show("clk", cb); return 0; }
static PLI_INT32 on_bus(p_cb_data cb) { show("bus", cb); return 0; }

static void put(const char *name, int value, PLI_INT32 mode)
{
   s_vpi_value v = { .format = vpiIntVal, .value.integer = value };
   s_vpi_time t = { .type = vpiSimTime };
   vpi_put_value(vpi_test_lookup(name), &v, &t, mode);
   check_error();
}

static void watch(const char *name, PLI_INT32 (*fn)(p_cb_data))
{
   static s_vpi_value v = { .format = vpiIntVal };
   static s_vpi_time tm = { .type = vpiSuppressTime };
   s_cb_data cbd = {
      .reason = cbValueChange,
      .cb_rtn = fn,
      .obj    = vpi_test_lookup(name),
      .value  = &v,
      .time   = &tm,
   };
   check_handle(vpi_register_cb(&cbd));
}

static PLI_INT32 rw_a(p_cb_data cb)
{
   vpi_printf("rw: put inertial\n");
   put("vpi_put_now1.clk", 1, vpiInertialDelay);
   watch("vpi_put_now1.clk", on_clk);
   put("vpi_put_now1.bus", 5, vpiInertialDelay);
   watch("vpi_put_now1.bus", on_bus);
   return 0;
}

static PLI_INT32 rw_b(p_cb_data cb)
{
   vpi_printf("rw: put transport\n");
   put("vpi_put_now1.clk", 0, vpiTransportDelay);
   put("vpi_put_now1.bus", 6, vpiTransportDelay);
   return 0;
}

static PLI_INT32 at_1(p_cb_data cb)
{
   vpi_test_cb(cbReadWriteSynch, rw_a, 0, NULL);
   return 0;
}

static PLI_INT32 at_2(p_cb_data cb)
{
   vpi_test_cb(cbReadWriteSynch, rw_b, 0, NULL);
   return 0;
}

static PLI_INT32 rw_0(p_cb_data cb)
{
   vpi_printf("rw: put 0\n");
   put("vpi_put_now1.clk", 0, vpiInertialDelay);
   return 0;
}

static PLI_INT32 on_start(p_cb_data cb)
{
   vpi_test_cb(cbReadWriteSynch, rw_0, 0, NULL);
   vpi_test_cb(cbAfterDelay, at_1, 1, NULL);
   vpi_test_cb(cbAfterDelay, at_2, 2, NULL);
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

void vpi_put_now1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, on_start, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, on_end, 0, NULL);
}

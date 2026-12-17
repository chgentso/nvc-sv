#include "vpi_test.h"

#include <stdio.h>

// Puts with an inertial or transport delay of zero made from a
// cbStartOfSimulation callback, as a testbench library starts its clock
// (vpi_t0sched1.sv): they are events of time zero that take effect once
// the processes started and the time-zero delta cycles settled, so the
// flop sees the edge and the value change callback reads the values the
// design gives its nets.  A later put with no delay on the same object
// comes after them.

static void show_value(const char *what, const char *name)
{
   s_vpi_value v = { .format = vpiBinStrVal };
   vpi_get_value(vpi_test_lookup(name), &v);
   check_error();
   vpi_printf(" %s=%s", what, v.value.str);
}

static PLI_INT32 on_clk(p_cb_data cb)
{
   vpi_printf("%u: clk changed:", (unsigned)vpi_test_now());
   show_value("clk", "vpi_t0sched1.clk");
   show_value("o", "vpi_t0sched1.o");
   show_value("c", "vpi_t0sched1.c");
   vpi_printf("\n");
   return 0;
}

static void put(const char *name, const char *value, PLI_INT32 mode)
{
   s_vpi_value v = { .format = vpiBinStrVal, .value.str = (char *)value };
   s_vpi_time t = { .type = vpiSimTime };
   vpi_put_value(vpi_test_lookup(name), &v, &t, mode);
   check_error();
}

static PLI_INT32 on_start(p_cb_data cb)
{
   static s_vpi_value v = { .format = vpiIntVal };
   static s_vpi_time tm = { .type = vpiSuppressTime };
   s_cb_data cbd = {
      .reason = cbValueChange,
      .cb_rtn = on_clk,
      .obj    = vpi_test_lookup("vpi_t0sched1.clk"),
      .value  = &v,
      .time   = &tm,
   };
   check_handle(vpi_register_cb(&cbd));

   put("vpi_t0sched1.clk", "1", vpiInertialDelay);
   vpi_printf("start: put clk 1 inertial 0:");
   show_value("clk", "vpi_t0sched1.clk");   // A scheduled event
   vpi_printf("\n");

   // Two events of the same object in the order they were made
   put("vpi_t0sched1.d", "1", vpiTransportDelay);
   put("vpi_t0sched1.d", "0", vpiTransportDelay);

   // An inertial put removes the event scheduled before
   put("vpi_t0sched1.f", "1", vpiInertialDelay);
   put("vpi_t0sched1.f", "0", vpiInertialDelay);

   // A put with no delay comes after the event scheduled before
   put("vpi_t0sched1.e", "1", vpiInertialDelay);
   put("vpi_t0sched1.e", "0", vpiNoDelay);
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

void vpi_t0sched1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, on_start, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, on_end, 0, NULL);
}

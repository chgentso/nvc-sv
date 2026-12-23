#include "vpi_test.h"

#include <stdio.h>

// Zero-delay inertial and transport puts made from cbNextSimTime at time
// zero, before the initial/always processes of delta 0 have started
// (vpi_t0sched2.sv): they wait for the time-zero processes to start and
// delta cycles to settle, just like puts from cbStartOfSimulation.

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
   show_value("clk", "vpi_t0sched2.clk");
   show_value("o", "vpi_t0sched2.o");
   show_value("c", "vpi_t0sched2.c");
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

static PLI_INT32 on_next_t0(p_cb_data cb)
{
   static s_vpi_value v = { .format = vpiIntVal };
   static s_vpi_time tm = { .type = vpiSuppressTime };
   s_cb_data cbd = {
      .reason = cbValueChange,
      .cb_rtn = on_clk,
      .obj    = vpi_test_lookup("vpi_t0sched2.clk"),
      .value  = &v,
      .time   = &tm,
   };
   check_handle(vpi_register_cb(&cbd));

   put("vpi_t0sched2.clk", "1", vpiInertialDelay);
   vpi_printf("next_t0: put clk 1 inertial 0:");
   show_value("clk", "vpi_t0sched2.clk");   // Still z until deferred put fires
   vpi_printf("\n");

   // Cancel the inertial put queued on f during cbStartOfSimulation
   put("vpi_t0sched2.f", "0", vpiInertialDelay);

   // Two transport puts in order
   put("vpi_t0sched2.d", "1", vpiTransportDelay);
   put("vpi_t0sched2.d", "0", vpiTransportDelay);
   return 0;
}

static PLI_INT32 on_start(p_cb_data cb)
{
   // Queued at cbStartOfSimulation, later cancelled in cbNextSimTime at t=0
   put("vpi_t0sched2.f", "1", vpiInertialDelay);
   vpi_test_cb(cbNextSimTime, on_next_t0, 0, NULL);
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

void vpi_t0sched2_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, on_start, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, on_end, 0, NULL);
}

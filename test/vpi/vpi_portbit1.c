#include "vpi_test.h"

#include <stdio.h>
#include <string.h>

// One-bit ports of the elements of an array of instances (vpi_portbit1.sv)

static vpiHandle port_of(int i, const char *port)
{
   char name[64];
   snprintf(name, sizeof(name), "vpi_portbit1.u[%d].s.%s", i, port);
   return vpi_test_lookup(name);
}

static int get_int(vpiHandle h)
{
   s_vpi_value v = { .format = vpiIntVal };
   vpi_get_value(h, &v);
   check_error();
   return v.value.integer;
}

static void show_clocks(void)
{
   char buf[16] = "";
   for (int i = 0; i < 8; i++) {
      s_vpi_value v = { .format = vpiBinStrVal };
      vpi_get_value(port_of(i, "clk"), &v);
      check_error();
      strncat(buf, v.value.str, 1);
   }
   vpi_printf("%u: clk=%s\n", (unsigned)vpi_test_now(), buf);
}

static void put(int i, int value, PLI_INT32 flags, unsigned delay)
{
   s_vpi_value v = { .format = vpiIntVal, .value.integer = value };
   s_vpi_time t = { .type = vpiSimTime, .low = delay };
   vpi_put_value(port_of(i, "clk"), &v, &t, flags);
   check_error();
   vpi_printf("%u: put u%d.clk=%d flags=%d delay=%u now %d\n",
              (unsigned)vpi_test_now(), i, value, (int)flags, delay,
              get_int(port_of(i, "clk")));
}

static PLI_INT32 on_change(p_cb_data cb)
{
   vpi_printf("%u: change %s=%d\n", (unsigned)vpi_test_now(),
              vpi_get_str(vpiFullName, cb->obj), cb->value->value.integer);
   return 0;
}

static void watch(vpiHandle h)
{
   static s_vpi_time t = { .type = vpiSimTime };
   static s_vpi_value v = { .format = vpiIntVal };
   s_cb_data cbd = {
      .reason = cbValueChange,
      .cb_rtn = on_change,
      .obj    = h,
      .time   = &t,
      .value  = &v,
   };
   check_handle(vpi_register_cb(&cbd));
}

static PLI_INT32 at_13(p_cb_data cb)
{
   // The clock is low, the data port of each element its own slice
   show_clocks();
   for (int i = 0; i < 8; i++) {
      check_int(get_int(port_of(i, "clk")), 0);
      check_int(get_int(port_of(i, "d")), i);
   }

   vpiHandle d5 = port_of(5, "d");
   check_int(get_int(vpi_handle_by_index(d5, 2)), 1);
   check_int(get_int(vpi_handle_by_index(d5, 1)), 0);
   check_int(get_int(vpi_test_lookup("vpi_portbit1.u[6].s.d[1]")), 1);
   return 0;
}

static PLI_INT32 at_17(p_cb_data cb)
{
   show_clocks();
   for (int i = 0; i < 8; i++)
      check_int(get_int(port_of(i, "clk")), 1);

   // The nets of one element by iteration
   vpiHandle scope = vpi_test_lookup("vpi_portbit1.u[4].s");
   vpiHandle it = vpi_iterate(vpiNet, scope);
   for (vpiHandle h; it != NULL && (h = vpi_scan(it)); ) {
      s_vpi_value v = { .format = vpiBinStrVal };
      vpi_get_value(h, &v);
      vpi_printf("%u: %s=%s\n", (unsigned)vpi_test_now(),
                 vpi_get_str(vpiFullName, h), v.value.str);
   }
   return 0;
}

static PLI_INT32 at_27(p_cb_data cb)
{
   // Elements 1 and 7 are disabled (en=8'h7d)
   show_clocks();
   check_int(get_int(port_of(1, "clk")), 0);
   check_int(get_int(port_of(7, "clk")), 0);
   check_int(get_int(port_of(3, "clk")), 1);
   return 0;
}

static PLI_INT32 at_33(p_cb_data cb)
{
   put(3, 1, vpiForceFlag, 0);
   check_int(get_int(port_of(3, "clk")), 1);
   check_int(get_int(port_of(2, "clk")), 0);
   check_int(get_int(port_of(4, "clk")), 0);
   show_clocks();
   return 0;
}

static PLI_INT32 at_43(p_cb_data cb)
{
   check_int(get_int(port_of(3, "clk")), 1);
   put(5, 0, vpiForceFlag, 0);
   show_clocks();
   return 0;
}

static PLI_INT32 at_47(p_cb_data cb)
{
   put(3, 0, vpiReleaseFlag, 0);
   show_clocks();
   return 0;
}

static PLI_INT32 at_52(p_cb_data cb)
{
   put(6, 1, vpiTransportDelay, 2);
   check_int(get_int(port_of(6, "clk")), 0);
   return 0;
}

static PLI_INT32 at_55(p_cb_data cb)
{
   show_clocks();
   return 0;
}

static PLI_INT32 at_62(p_cb_data cb)
{
   put(1, 1, vpiInertialDelay, 1);
   return 0;
}

static PLI_INT32 at_73(p_cb_data cb)
{
   put(2, 1, vpiNoDelay, 0);
   check_int(get_int(port_of(2, "clk")), 1);
   check_int(get_int(port_of(3, "clk")), 0);
   show_clocks();
   return 0;
}

static PLI_INT32 at_78(p_cb_data cb)
{
   // The clock is high: the released bit rises
   put(5, 0, vpiReleaseFlag, 0);
   check_int(get_int(port_of(5, "clk")), 1);
   show_clocks();
   return 0;
}

static PLI_INT32 at_83(p_cb_data cb)
{
   put(7, 1, vpiTransportDelay, 4);
   put(0, 1, vpiTransportDelay, 1);
   return 0;
}

static PLI_INT32 on_start(p_cb_data cb)
{
   watch(port_of(3, "clk"));
   watch(port_of(6, "clk"));
   watch(vpi_test_lookup("vpi_portbit1.u[5].s.d[2]"));

   vpi_test_cb(cbAfterDelay, at_13, 13, NULL);
   vpi_test_cb(cbAfterDelay, at_17, 17, NULL);
   vpi_test_cb(cbAfterDelay, at_27, 27, NULL);
   vpi_test_cb(cbAfterDelay, at_33, 33, NULL);
   vpi_test_cb(cbAfterDelay, at_43, 43, NULL);
   vpi_test_cb(cbAfterDelay, at_47, 47, NULL);
   vpi_test_cb(cbAfterDelay, at_52, 52, NULL);
   vpi_test_cb(cbAfterDelay, at_55, 55, NULL);
   vpi_test_cb(cbAfterDelay, at_62, 62, NULL);
   vpi_test_cb(cbAfterDelay, at_73, 73, NULL);
   vpi_test_cb(cbAfterDelay, at_78, 78, NULL);
   vpi_test_cb(cbAfterDelay, at_83, 83, NULL);
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

void vpi_portbit1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, on_start, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, on_end, 0, NULL);
}

#include "sv_vpi_user.h"
#include "vpi_test.h"

#include <string.h>

// Integer and time nets report vpiIntegerNet / vpiTimeNet (IEEE 1800-2017 37.16)
// and are yielded by vpi_iterate(vpiNet, mod) (vpi_int_time_net1.sv)

static void check_int_net(const char *path, PLI_INT32 expected_val)
{
   vpiHandle h = vpi_test_lookup(path);
   check_int(vpi_get(vpiType, h), vpiIntegerNet);
   check_string(vpi_get_str(vpiType, h), "vpiIntegerNet");
   check_int(vpi_get(vpiNetType, h), vpiWire);
   check_int(vpi_get(vpiSize, h), 32);
   check_int(vpi_get(vpiVector, h), 1);
   check_int(vpi_get(vpiScalar, h), 0);
   check_int(vpi_get(vpiSigned, h), 1);

   s_vpi_value val = { .format = vpiObjTypeVal };
   vpi_get_value(h, &val);
   check_error();
   check_int(val.format, vpiIntVal);
   check_int(val.value.integer, expected_val);

   s_vpi_value iv = { .format = vpiIntVal };
   vpi_get_value(h, &iv);
   check_error();
   check_int(iv.value.integer, expected_val);
}

static void check_time_net(const char *path, PLI_UINT32 exp_high,
                           PLI_UINT32 exp_low)
{
   vpiHandle h = vpi_test_lookup(path);
   check_int(vpi_get(vpiType, h), vpiTimeNet);
   check_string(vpi_get_str(vpiType, h), "vpiTimeNet");
   check_int(vpi_get(vpiNetType, h), vpiWire);
   check_int(vpi_get(vpiSize, h), 64);
   check_int(vpi_get(vpiVector, h), 1);
   check_int(vpi_get(vpiScalar, h), 0);
   check_int(vpi_get(vpiSigned, h), 0);

   s_vpi_value val = { .format = vpiObjTypeVal };
   vpi_get_value(h, &val);
   check_error();
   check_int(val.format, vpiTimeVal);
   check_int(val.value.time->high, exp_high);
   check_int(val.value.time->low, exp_low);

   s_vpi_value tv = { .format = vpiTimeVal };
   vpi_get_value(h, &tv);
   check_error();
   check_int(tv.value.time->high, exp_high);
   check_int(tv.value.time->low, exp_low);
}

static void check_int_var(const char *path, PLI_INT32 expected_val)
{
   vpiHandle h = vpi_test_lookup(path);
   check_int(vpi_get(vpiType, h), vpiIntegerVar);
   check_string(vpi_get_str(vpiType, h), "vpiIntegerVar");
   check_int(vpi_get(vpiSize, h), 32);
   check_int(vpi_get(vpiVector, h), 1);
   check_int(vpi_get(vpiScalar, h), 0);
   check_int(vpi_get(vpiSigned, h), 1);

   s_vpi_value val = { .format = vpiObjTypeVal };
   vpi_get_value(h, &val);
   check_error();
   check_int(val.format, vpiIntVal);
   check_int(val.value.integer, expected_val);
}

static PLI_INT32 at_1ns(p_cb_data cb)
{
   check_int_net("vpi_int_time_net1.u_sub.i_int", -123);
   check_time_net("vpi_int_time_net1.u_sub.i_time", 2, 5);
   check_int_net("vpi_int_time_net1.u_sub.w_int", -42);
   check_time_net("vpi_int_time_net1.u_sub.w_time", 3, 9);
   check_int_var("vpi_int_time_net1.u_sub.o_int", -123);
   check_int_var("vpi_int_time_net1.u_sub.iv_int", 77);

   vpiHandle sub = vpi_test_lookup("vpi_int_time_net1.u_sub");

   // vpi_iterate(vpiNet, mod) yields vpiNet, vpiIntegerNet, and vpiTimeNet
   int nnets = 0, seen_i_int = 0, seen_i_time = 0, seen_w_int = 0,
       seen_w_time = 0, seen_w_vec = 0;
   vpiHandle it = vpi_iterate(vpiNet, sub);
   check_handle(it);
   for (vpiHandle h; (h = vpi_scan(it)) != NULL; ) {
      const char *name = vpi_get_str(vpiName, h);
      nnets++;
      if (strcmp(name, "i_int") == 0)
         seen_i_int++;
      else if (strcmp(name, "i_time") == 0)
         seen_i_time++;
      else if (strcmp(name, "w_int") == 0)
         seen_w_int++;
      else if (strcmp(name, "w_time") == 0)
         seen_w_time++;
      else if (strcmp(name, "w_vec") == 0)
         seen_w_vec++;
      else
         vpi_test_fail(__FILE__, __LINE__, "unexpected net '%s'", name);
   }
   check_int(nnets, 5);
   check_int(seen_i_int, 1);
   check_int(seen_i_time, 1);
   check_int(seen_w_int, 1);
   check_int(seen_w_time, 1);
   check_int(seen_w_vec, 1);

   // Subtype-specific iterators return only that subtype
   int nint = 0;
   it = vpi_iterate(vpiIntegerNet, sub);
   check_handle(it);
   for (vpiHandle h; (h = vpi_scan(it)) != NULL; ) {
      check_int(vpi_get(vpiType, h), vpiIntegerNet);
      nint++;
   }
   check_int(nint, 2);

   int ntime = 0;
   it = vpi_iterate(vpiTimeNet, sub);
   check_handle(it);
   for (vpiHandle h; (h = vpi_scan(it)) != NULL; ) {
      check_int(vpi_get(vpiType, h), vpiTimeNet);
      ntime++;
   }
   check_int(ntime, 2);

   int nvars = 0;
   it = vpi_iterate(vpiVariables, sub);
   check_handle(it);
   for (vpiHandle h; (h = vpi_scan(it)) != NULL; ) {
      check_int(vpi_get(vpiType, h), vpiIntegerVar);
      nvars++;
   }
   check_int(nvars, 2);

   return 0;
}

static PLI_INT32 start_of_sim(p_cb_data cb)
{
   vpi_test_cb(cbAfterDelay, at_1ns, 1, NULL);
   return 0;
}

static PLI_INT32 end_of_sim(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

void vpi_int_time_net1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, start_of_sim, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, end_of_sim, 0, NULL);
}

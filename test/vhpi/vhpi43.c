// Four levels of alternating languages below a VHDL top level: every
// level is reached by descending through VHPI and its objects are read,
// forced and watched (regress/vhpi43.vhd, vhpi43.sv)

#include "vhpi_test.h"

#include <stdio.h>
#include <string.h>

static int step, v1n_changes, e2s_changes, v3r_changes;

static void dump(vhpiHandleT region, int depth)
{
   vhpi_printf("%*s%s %s", depth * 2, "",
               vhpi_get_str(vhpiKindStrP, region),
               vhpi_get_str(vhpiFullNameP, region));

   vhpiHandleT it = vhpi_iterator(vhpiDecls, region);
   for (vhpiHandleT d; it && (d = vhpi_scan(it)); vhpi_release_handle(d)) {
      vhpiHandleT base = vhpi_handle(vhpiBaseType, d);
      vhpi_printf("%*s%s %s : %s", depth * 2 + 2, "",
                  vhpi_get_str(vhpiKindStrP, d), vhpi_get_str(vhpiNameP, d),
                  base ? (char *)vhpi_get_str(vhpiNameP, base) : "-");
      if (base) vhpi_release_handle(base);
   }

   it = vhpi_iterator(vhpiInternalRegions, region);
   for (vhpiHandleT r; it && (r = vhpi_scan(it)); vhpi_release_handle(r))
      dump(r, depth + 1);
}

static void check(const char *name, const char *expect)
{
   vhpiHandleT h = VHPI_CHECK(vhpi_handle_by_name(name, NULL));
   char buf[64];
   vhpiValueT value = {
      .format    = expect[0] == '#' ? vhpiIntVal : vhpiBinStrVal,
      .bufSize   = sizeof(buf),
      .value.str = (vhpiCharT *)buf,
   };
   VHPI_CHECK(vhpi_get_value(h, &value));
   if (value.format == vhpiIntVal)
      snprintf(buf, sizeof(buf), "#%d", value.value.intg);
   vhpi_printf("%s = %s", name, buf);
   if (strcmp(buf, expect) != 0)
      vhpi_assert(vhpiFailure, "%s is %s, expected %s", name, buf, expect);
   vhpi_release_handle(h);
}

static void put(const char *name, const char *str, vhpiPutValueModeT mode)
{
   vhpiHandleT h = VHPI_CHECK(vhpi_handle_by_name(name, NULL));
   vhpiValueT value = {
      .format    = vhpiBinStrVal,
      .bufSize   = strlen(str) + 1,
      .value.str = (vhpiCharT *)str,
   };
   VHPI_CHECK(vhpi_put_value(h, &value, mode));
   vhpi_release_handle(h);
}

static void value_change(const vhpiCbDataT *cb_data)
{
   (*(int *)cb_data->user_data)++;
}

static void watch(const char *name, int *count)
{
   vhpiHandleT h = VHPI_CHECK(vhpi_handle_by_name(name, NULL));
   vhpiCbDataT cb = {
      .reason    = vhpiCbValueChange,
      .cb_rtn    = value_change,
      .obj       = h,
      .user_data = count,
   };
   VHPI_CHECK(vhpi_register_cb(&cb, 0));
   vhpi_release_handle(h);
}

static void next_step(const vhpiCbDataT *cb_data);

static void after_10ns(void)
{
   static vhpiTimeT delay = { .low = 10000000 };
   vhpiCbDataT cb = {
      .reason = vhpiCbAfterDelay,
      .cb_rtn = next_step,
      .time   = &delay,
   };
   VHPI_CHECK(vhpi_register_cb(&cb, 0));
}

static void next_step(const vhpiCbDataT *cb_data)
{
   switch (step++) {
   case 0:   // 25 ns: a = C
      check(":vhpi43:a", "1100");
      check(":vhpi43:u1:a", "1100");           // Level 2 (component port)
      check(":vhpi43:u1:v1n", "1101");         // Level 2 (Verilog net)
      check(":vhpi43:u1:u2:x", "1101");        // Level 3 (VHDL port)
      check(":vhpi43:u1:u2:e2s", "0111");      // Level 3 (VHDL signal)
      check(":vhpi43:u1:u2:e2i", "#42");
      check(":vhpi43:u1:u2:u3:b", "0111");     // Level 4 (component port)
      check(":vhpi43:u1:u2:u3:v3r", "1000");   // Level 4 (Verilog net)
      check(":vhpi43:y", "1000");
      check(":vhpi43:a(2)", "1");                  // Elements by name
      check(":vhpi43:u1:u2:e2s(3)", "0");
      check(":vhpi43:u1:u2:u3:v3r(3)", "1");
      watch(":vhpi43:u1:v1n", &v1n_changes);
      watch(":vhpi43:u1:u2:e2s", &e2s_changes);
      watch(":vhpi43:u1:u2:u3:v3r", &v3r_changes);
      put(":vhpi43:u1:v1n", "0000", vhpiForcePropagate);
      break;
   case 1:   // 35 ns
      check(":vhpi43:u1:u2:x", "0000");
      check(":vhpi43:u1:u2:e2s", "1010");
      check(":vhpi43:u1:u2:u3:v3r", "0101");
      check(":vhpi43:y", "0101");
      put(":vhpi43:u1:v1n", "0000", vhpiRelease);
      break;
   case 2:   // 45 ns
      check(":vhpi43:u1:u2:e2s", "0111");
      put(":vhpi43:u1:u2:e2s", "1111", vhpiForcePropagate);
      break;
   case 3:   // 55 ns
      check(":vhpi43:u1:u2:u3:b", "1111");
      check(":vhpi43:u1:u2:u3:v3r", "0000");
      check(":vhpi43:y", "0000");
      put(":vhpi43:u1:u2:e2s", "0000", vhpiRelease);
      break;
   case 4:   // 65 ns
      check(":vhpi43:u1:u2:u3:v3r", "1000");
      put(":vhpi43:u1:u2:u3:v3r", "1001", vhpiForcePropagate);
      break;
   case 5:   // 75 ns
      check(":vhpi43:u1:u2:u3:c", "1001");
      check(":vhpi43:y", "1001");
      put(":vhpi43:u1:u2:u3:v3r", "0000", vhpiRelease);
      break;
   case 6:   // 85 ns
      check(":vhpi43:y", "1000");
      return;
   }

   after_10ns();
}

static void start_of_sim(const vhpiCbDataT *cb_data)
{
   vhpiHandleT root = VHPI_CHECK(vhpi_handle(vhpiRootInst, NULL));
   dump(root, 0);
   vhpi_release_handle(root);

   static vhpiTimeT delay = { .low = 25000000 };
   vhpiCbDataT cb = {
      .reason = vhpiCbAfterDelay,
      .cb_rtn = next_step,
      .time   = &delay,
   };
   VHPI_CHECK(vhpi_register_cb(&cb, 0));
}

static void end_of_sim(const vhpiCbDataT *cb_data)
{
   vhpi_printf("v1n changed %d times, e2s changed %d times, v3r changed %d "
               "times", v1n_changes, e2s_changes, v3r_changes);
   fail_unless(step == 7);
   // v1n: 25, 35 ns; e2s: 25, 35, 45, 55 ns; v3r: 25, 35, 45, 55, 65, 75 ns
   fail_unless(v1n_changes == 2);
   fail_unless(e2s_changes == 4);
   fail_unless(v3r_changes == 6);
}

void vhpi43_startup(void)
{
   vhpiCbDataT cb_data = {
      .reason = vhpiCbStartOfSimulation,
      .cb_rtn = start_of_sim,
   };
   VHPI_CHECK(vhpi_register_cb(&cb_data, 0));

   vhpiCbDataT end_cb = {
      .reason = vhpiCbEndOfSimulation,
      .cb_rtn = end_of_sim,
   };
   VHPI_CHECK(vhpi_register_cb(&end_cb, 0));
}

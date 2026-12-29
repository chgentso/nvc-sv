// Real, string and array variables, a Verilog instance and a generate
// scope inside a Verilog module instantiated as a component below a VHDL
// top level (regress/vhpi42.vhd, vhpi42.sv)

#include "vhpi_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void dump(vhpiHandleT region, int depth)
{
   vhpi_printf("%*sregion %s %s", depth * 2, "",
               vhpi_get_str(vhpiKindStrP, region),
               vhpi_get_str(vhpiFullNameP, region));

   vhpiHandleT it = vhpi_iterator(vhpiDecls, region);
   for (vhpiHandleT d; it && (d = vhpi_scan(it)); vhpi_release_handle(d)) {
      vhpiHandleT type = vhpi_handle(vhpiType, d);
      vhpiHandleT base = vhpi_handle(vhpiBaseType, d);
      vhpi_printf("%*s%s %s : %s / %s size %d", depth * 2 + 2, "",
                  vhpi_get_str(vhpiKindStrP, d), vhpi_get_str(vhpiNameP, d),
                  type ? (char *)vhpi_get_str(vhpiKindStrP, type) : "-",
                  base ? (char *)vhpi_get_str(vhpiKindStrP, base) : "-",
                  vhpi_get(vhpiSizeP, d));
      if (type) vhpi_release_handle(type);
      if (base) vhpi_release_handle(base);
   }

   it = vhpi_iterator(vhpiInternalRegions, region);
   for (vhpiHandleT r; it && (r = vhpi_scan(it)); vhpi_release_handle(r))
      dump(r, depth + 1);
}

static vhpiHandleT h(const char *name)
{
   char buf[128];
   snprintf(buf, sizeof(buf), ":vhpi42:u:%s", name);
   return VHPI_CHECK(vhpi_handle_by_name(buf, NULL));
}

static void check_bin(const char *name, const char *expect)
{
   vhpiHandleT hdl = h(name);
   char buf[64];
   vhpiValueT value = {
      .format    = vhpiBinStrVal,
      .bufSize   = sizeof(buf),
      .value.str = (vhpiCharT *)buf,
   };
   VHPI_CHECK(vhpi_get_value(hdl, &value));
   vhpi_printf("%s = %s", vhpi_get_str(vhpiFullNameP, hdl), buf);
   if (strcmp(buf, expect) != 0)
      vhpi_assert(vhpiFailure, "%s is %s, expected %s", name, buf, expect);
   vhpi_release_handle(hdl);
}

static void check_real(const char *name, double expect)
{
   vhpiHandleT hdl = h(name);
   vhpiValueT value = { .format = vhpiRealVal };
   VHPI_CHECK(vhpi_get_value(hdl, &value));
   vhpi_printf("%s = %g", vhpi_get_str(vhpiFullNameP, hdl), value.value.real);
   if (value.value.real != expect)
      vhpi_assert(vhpiFailure, "%s is %g, expected %g", name,
                  value.value.real, expect);
   vhpi_release_handle(hdl);
}

static void check_str(const char *name, const char *expect)
{
   vhpiHandleT hdl = h(name);
   char buf[64];
   vhpiValueT value = {
      .format    = vhpiStrVal,
      .bufSize   = sizeof(buf),
      .value.str = (vhpiCharT *)buf,
   };
   VHPI_CHECK(vhpi_get_value(hdl, &value));
   vhpi_printf("%s = \"%s\" size %d", vhpi_get_str(vhpiFullNameP, hdl), buf,
               vhpi_get(vhpiSizeP, hdl));
   if (strcmp(buf, expect) != 0)
      vhpi_assert(vhpiFailure, "%s is %s, expected %s", name, buf, expect);
   vhpi_release_handle(hdl);
}

static void put_bin(const char *name, const char *str, vhpiPutValueModeT mode)
{
   vhpiHandleT hdl = h(name);
   vhpiValueT value = {
      .format    = vhpiBinStrVal,
      .bufSize   = strlen(str) + 1,
      .value.str = (vhpiCharT *)str,
   };
   VHPI_CHECK(vhpi_put_value(hdl, &value, mode));
   vhpi_release_handle(hdl);
}

static void put_real(const char *name, double r, vhpiPutValueModeT mode)
{
   vhpiHandleT hdl = h(name);
   vhpiValueT value = { .format = vhpiRealVal, .value.real = r };
   VHPI_CHECK(vhpi_put_value(hdl, &value, mode));
   vhpi_release_handle(hdl);
}

static void expect_error(const char *what, int failed)
{
   vhpiErrorInfoT info;
   fail_unless(failed);
   if (vhpi_check_error(&info))
      vhpi_printf("%s: %s", what, info.message);
   else
      vhpi_assert(vhpiFailure, "%s: no error", what);
}

static int step, mem_changes, rv_changes, y_changes;

static void value_change(const vhpiCbDataT *cb_data)
{
   (*(int *)cb_data->user_data)++;
}

static void watch(const char *name, int *count)
{
   vhpiHandleT hdl = h(name);
   vhpiCbDataT cb = {
      .reason    = vhpiCbValueChange,
      .cb_rtn    = value_change,
      .obj       = hdl,
      .user_data = count,
   };
   VHPI_CHECK(vhpi_register_cb(&cb, 0));
   vhpi_release_handle(hdl);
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
   case 0:   // 10 ns
      {
         check_real("rv", 1.25);
         check_real("sr", 0.5);
         check_real("rt", 2.0);
         check_str("str", "hello");
         check_bin("mem(2)", "00110011");
         check_bin("bits", "XZ10");
         check_bin("bits(1)", "1");
         check_real("ra(0)", 0.5);
         check_bin("w", "1010");
         check_bin("w(3)", "1");
         check_bin("ps", "101");
         check_bin("sub:t", "0110");
         check_bin("g(0):gv", "00");
         check_bin("g(1):gv", "01");

         // Elements by position: mem is 0 to 3, ra is 1 downto 0
         vhpiHandleT mem = h("mem"), ra = h("ra");
         vhpiHandleT mem0 = VHPI_CHECK(
            vhpi_handle_by_index(vhpiIndexedNames, mem, 0));
         vhpiHandleT ra0 = VHPI_CHECK(
            vhpi_handle_by_index(vhpiIndexedNames, ra, 0));
         check_string(vhpi_get_str(vhpiNameP, mem0), "mem(0)");
         check_string(vhpi_get_str(vhpiNameP, ra0), "ra(1)");

         vhpiHandleT mit = VHPI_CHECK(vhpi_iterator(vhpiIndexedNames, mem));
         int nelems = 0;
         for (vhpiHandleT e; (e = vhpi_scan(mit)); vhpi_release_handle(e))
            nelems++;
         fail_unless(nelems == 4);

         // The whole of an array of vectors has no value of its own
         char buf[64];
         vhpiValueT value = {
            .format    = vhpiBinStrVal,
            .bufSize   = sizeof(buf),
            .value.str = (vhpiCharT *)buf,
         };
         expect_error("mem", vhpi_get_value(mem, &value) != 0);

         vhpi_release_handle(mem0);
         vhpi_release_handle(ra0);
         vhpi_release_handle(mem);
         vhpi_release_handle(ra);

         vhpiHandleT sa = h("sub:a");
         fail_unless(vhpi_get(vhpiKindP, sa) == vhpiPortDeclK);
         fail_unless(vhpi_get(vhpiModeP, sa) == vhpiInMode);
         vhpi_release_handle(sa);

         // An unpacked structure is not a VHPI object
         expect_error("us", vhpi_handle_by_name(":vhpi42:u:us", NULL) == NULL);

         put_real("rv", 3.75, vhpiDepositPropagate);
         vhpiHandleT hs = h("str");
         char *short_s = malloc(4);
         fail_if(short_s == NULL);
         memcpy(short_s, "bye", 4);
         vhpiValueT sv = {
            .format    = vhpiStrVal,
            .bufSize   = 64,
            .value.str = (vhpiCharT *)short_s,
         };
         VHPI_CHECK(vhpi_put_value(hs, &sv, vhpiDepositPropagate));
         free(short_s);
         vhpi_release_handle(hs);
         put_bin("mem(2)", "10101010", vhpiDepositPropagate);
         put_bin("bits", "1H0L", vhpiDepositPropagate);
         put_real("ra(0)", 2.0, vhpiDepositPropagate);
         put_bin("w(0)", "1", vhpiDepositPropagate);
         put_bin("g(1):gv", "11", vhpiDepositPropagate);
         put_bin("sub:t", "1111", vhpiForcePropagate);

         watch("mem", &mem_changes);
         watch("rv", &rv_changes);
         watch("sub:y", &y_changes);
      }
      break;
   case 1:   // 20 ns
      check_real("rv", 3.75);
      check_str("str", "bye");
      check_bin("mem(2)", "10101010");
      check_bin("bits", "1100");
      check_real("ra(0)", 2.0);
      check_bin("w", "1011");
      check_bin("g(1):gv", "11");
      check_bin("sub:t", "1111");
      check_bin("q", "1111");   // Clocked in at 15 ns
      put_bin("sub:t", "0000", vhpiRelease);
      put_bin("mem(3)", "00000000", vhpiDepositPropagate);
      put_real("rv", 9.5, vhpiForcePropagate);
      break;
   case 2:   // 30 ns
      check_bin("sub:t", "0110");
      check_bin("q", "0110");   // Clocked in at 25 ns
      check_real("rv", 9.5);
      put_real("rv", 1.0, vhpiDepositPropagate);   // The force wins
      break;
   case 3:   // 40 ns
      check_real("rv", 9.5);
      put_real("rv", 0.0, vhpiRelease);
      break;
   case 4:   // 50 ns: a released variable keeps its value
      check_real("rv", 9.5);
      return;
   }

   after_10ns();
}

static void end_of_sim(const vhpiCbDataT *cb_data)
{
   vhpi_printf("mem changed %d times, rv changed %d times, y changed %d "
               "times", mem_changes, rv_changes, y_changes);
   fail_unless(step == 5);
   fail_unless(mem_changes == 1);   // mem(3) at 20 ns
   fail_unless(rv_changes == 1);    // Forced at 20 ns
   fail_unless(y_changes == 2);     // 15 and 25 ns
}

static void start_of_sim(const vhpiCbDataT *cb_data)
{
   vhpiHandleT u = VHPI_CHECK(vhpi_handle_by_name(":vhpi42:u", NULL));
   dump(u, 0);
   vhpi_release_handle(u);

   after_10ns();
}

void vhpi42_startup(void)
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

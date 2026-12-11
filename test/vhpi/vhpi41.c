// Reads, deposits, forces and watches the nets and variables of a Verilog
// module instantiated as a component below a VHDL top level
// (regress/vhpi41.vhd, vhpi41.sv)

#include "vhpi_test.h"

#include <string.h>

static vhpiHandleT ur0, ur, us, uflag, uw, uasc, ui, top_q, flag_cb;
static int step, r_changes, s_changes, flag_changes;

static void check_value(vhpiHandleT h, const char *expect, int line)
{
   char buf[40];
   vhpiValueT value = {
      .format    = vhpiBinStrVal,
      .bufSize   = sizeof(buf),
      .value.str = (vhpiCharT *)buf,
   };
   VHPI_CHECK(vhpi_get_value(h, &value));
   vhpi_printf("%s = %s", vhpi_get_str(vhpiNameP, h), buf);
   if (strcmp(buf, expect) != 0)
      vhpi_assert(vhpiFailure, "line %d: %s is %s, expected %s", line,
                  vhpi_get_str(vhpiFullNameP, h), buf, expect);
}

#define CHECK_VALUE(h, s) check_value((h), (s), __LINE__)

static void put(vhpiHandleT h, const char *str, vhpiPutValueModeT mode)
{
   vhpiValueT value = {
      .format    = vhpiBinStrVal,
      .bufSize   = strlen(str) + 1,
      .value.str = (vhpiCharT *)str,
   };
   VHPI_CHECK(vhpi_put_value(h, &value, mode));
}

static void check_range(vhpiHandleT h, int left, int right, int line)
{
   vhpiHandleT type = VHPI_CHECK(vhpi_handle(vhpiType, h));
   vhpiHandleT base = VHPI_CHECK(vhpi_handle(vhpiBaseType, type));
   check_string(vhpi_get_str(vhpiNameP, base), "STD_ULOGIC_VECTOR");

   vhpiHandleT it = VHPI_CHECK(vhpi_iterator(vhpiConstraints, type));
   vhpiHandleT range = VHPI_CHECK(vhpi_scan(it));
   const int l = vhpi_get(vhpiLeftBoundP, range);
   const int r = vhpi_get(vhpiRightBoundP, range);
   if (l != left || r != right)
      vhpi_assert(vhpiFailure, "line %d: %s has range %d to %d", line,
                  vhpi_get_str(vhpiNameP, h), l, r);
   fail_unless(vhpi_scan(it) == NULL);
   fail_unless(vhpi_get(vhpiSizeP, h) == (left > right ? left - right
                                          : right - left) + 1);
}

static void value_change(const vhpiCbDataT *cb_data)
{
   vhpi_printf("change %s", vhpi_get_str(vhpiNameP, cb_data->obj));
   (*(int *)cb_data->user_data)++;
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
      CHECK_VALUE(ur, "0101");
      CHECK_VALUE(ur0, "1");
      CHECK_VALUE(us, "0101");
      CHECK_VALUE(uflag, "X");
      CHECK_VALUE(uw, "X");
      CHECK_VALUE(uasc, "100");
      CHECK_VALUE(ui, "00000000000000000000000000000111");
      put(ur, "0011", vhpiDepositPropagate);
      break;
   case 1:   // 20 ns
      CHECK_VALUE(ur, "0011");
      CHECK_VALUE(us, "0011");
      CHECK_VALUE(top_q, "0011");
      put(uflag, "H", vhpiDepositPropagate);
      put(us, "1111", vhpiForcePropagate);
      break;
   case 2:   // 30 ns
      CHECK_VALUE(uflag, "1");
      CHECK_VALUE(uw, "1");
      CHECK_VALUE(us, "1111");
      CHECK_VALUE(top_q, "1111");
      put(ur, "0001", vhpiDepositPropagate);   // The force of s wins
      VHPI_CHECK(vhpi_remove_cb(flag_cb));
      break;
   case 3:   // 40 ns
      CHECK_VALUE(ur, "0001");
      CHECK_VALUE(us, "1111");
      VHPI_CHECK(vhpi_put_value(us, NULL, vhpiRelease));
      break;
   case 4:   // 50 ns: the value of the continuous assignment again
      CHECK_VALUE(us, "0001");
      CHECK_VALUE(top_q, "0001");
      put(ur, "1000", vhpiForcePropagate);
      break;
   case 5:   // 60 ns
      CHECK_VALUE(ur, "1000");
      CHECK_VALUE(ur0, "0");
      put(ur0, "1", vhpiDepositPropagate);   // The force of r wins
      CHECK_VALUE(us, "1000");
      put(ur, "0000", vhpiDepositPropagate);   // The force wins
      break;
   case 6:   // 70 ns
      CHECK_VALUE(ur, "1000");
      put(ur, "0000", vhpiRelease);
      break;
   case 7:   // 80 ns: a released variable keeps its value
      CHECK_VALUE(ur, "1000");
      put(uasc, "L-", vhpiDepositPropagate);   // Leftmost elements
      put(uflag, "Z", vhpiDepositPropagate);
      break;
   case 8:   // 90 ns
      CHECK_VALUE(uasc, "0X0");
      CHECK_VALUE(uflag, "Z");
      CHECK_VALUE(uw, "Z");
      return;
   }

   after_10ns();
}

static void start_of_sim(const vhpiCbDataT *cb_data)
{
   ur = VHPI_CHECK(vhpi_handle_by_name(":vhpi41:u:r", NULL));
   us = VHPI_CHECK(vhpi_handle_by_name(":vhpi41:u:s", NULL));
   uflag = VHPI_CHECK(vhpi_handle_by_name(":vhpi41:u:flag", NULL));
   uw = VHPI_CHECK(vhpi_handle_by_name(":vhpi41:u:w", NULL));
   uasc = VHPI_CHECK(vhpi_handle_by_name(":vhpi41:u:asc", NULL));
   ui = VHPI_CHECK(vhpi_handle_by_name(":vhpi41:u:i", NULL));
   top_q = VHPI_CHECK(vhpi_handle_by_name(":vhpi41:q", NULL));

   // A real variable has type real
   vhpiHandleT ux = VHPI_CHECK(vhpi_handle_by_name(":vhpi41:u:x", NULL));
   vhpiValueT xv = { .format = vhpiRealVal };
   VHPI_CHECK(vhpi_get_value(ux, &xv));
   fail_unless(xv.value.real == 1.5);
   vhpi_release_handle(ux);

   fail_unless(vhpi_get(vhpiKindP, ur) == vhpiSigDeclK);
   check_string(vhpi_get_str(vhpiFullNameP, ur), ":VHPI41:U:R");

   vhpiHandleT tf = VHPI_CHECK(vhpi_handle(vhpiType, uflag));
   check_string(vhpi_get_str(vhpiNameP, tf), "STD_ULOGIC");
   vhpi_release_handle(tf);
   fail_unless(vhpi_get(vhpiSizeP, uflag) == 1);

   check_range(ur, 3, 0, __LINE__);
   check_range(us, 3, 0, __LINE__);
   check_range(uasc, 0, 2, __LINE__);
   check_range(ui, 31, 0, __LINE__);

   // The declarations of the instance: the ports of the component, then
   // the nets and variables of the module
   vhpiHandleT u = VHPI_CHECK(vhpi_handle_by_name(":vhpi41:u", NULL));
   vhpiHandleT it = VHPI_CHECK(vhpi_iterator(vhpiDecls, u));
   for (vhpiHandleT d; (d = vhpi_scan(it)); vhpi_release_handle(d))
      vhpi_printf("decl %s", vhpi_get_str(vhpiNameP, d));

   // The elements of a vector: r is 3 downto 0
   ur0 = VHPI_CHECK(vhpi_handle_by_index(vhpiIndexedNames, ur, 3));
   check_string(vhpi_get_str(vhpiNameP, ur0), "r(0)");
   fail_unless(vhpi_get(vhpiKindP, ur0) == vhpiIndexedNameK);

   vhpiHandleT ur2 = VHPI_CHECK(vhpi_handle_by_name("r", u));
   fail_unless(vhpi_compare_handles(ur, ur2));
   vhpi_release_handle(ur2);
   vhpi_release_handle(u);

   vhpiCbDataT cb = {
      .reason    = vhpiCbValueChange,
      .cb_rtn    = value_change,
      .obj       = ur,
      .user_data = &r_changes,
   };
   VHPI_CHECK(vhpi_register_cb(&cb, 0));

   cb.obj = us;
   cb.user_data = &s_changes;
   VHPI_CHECK(vhpi_register_cb(&cb, 0));

   cb.obj = uflag;
   cb.user_data = &flag_changes;
   flag_cb = VHPI_CHECK(vhpi_register_cb(&cb, vhpiReturnCb));

   after_10ns();
}

static void end_of_sim(const vhpiCbDataT *cb_data)
{
   vhpi_printf("r changed %d times, s changed %d times, flag changed %d "
               "times", r_changes, s_changes, flag_changes);
   fail_unless(step == 9);
   // r: 10, 30, 50 ns; s: 0 ns (the continuous assignment), 10, 20,
   // 40, 50 ns; flag: 20 ns (then removed)
   fail_unless(r_changes == 3);
   fail_unless(s_changes == 5);
   fail_unless(flag_changes == 1);
}

void vhpi41_startup(void)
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

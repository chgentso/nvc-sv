// Reads, deposits and forces the ports of a Verilog module instantiated as
// a component below a VHDL top level (regress/vhpi39.vhd, vhpi39.sv)

#include "vhpi_test.h"

#include <string.h>

static vhpiHandleT ua, ub, uy, uz, top_y, top_z;
static int step, b_changes, z_changes;

static void check_value(vhpiHandleT h, const char *expect, int line)
{
   char buf[16];
   vhpiValueT value = {
      .format    = vhpiBinStrVal,
      .bufSize   = sizeof(buf),
      .value.str = (vhpiCharT *)buf,
   };
   VHPI_CHECK(vhpi_get_value(h, &value));
   vhpi_printf("%s = %s", vhpi_get_str(vhpiFullNameP, h), buf);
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

static void value_change(const vhpiCbDataT *cb_data)
{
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
   case 0:
      // Deposits on the input ports reach the Verilog module
      put(ua, "1", vhpiDepositPropagate);
      put(ub, "00000101", vhpiDepositPropagate);
      break;
   case 1:
      CHECK_VALUE(ua, "1");
      CHECK_VALUE(ub, "00000101");
      CHECK_VALUE(uy, "1");
      CHECK_VALUE(uz, "00000110");
      CHECK_VALUE(top_z, "00000110");
      put(ub, "00100000", vhpiForcePropagate);
      break;
   case 2:
      CHECK_VALUE(ub, "00100000");
      CHECK_VALUE(uz, "00100001");
      put(ub, "00000011", vhpiDepositPropagate);   // The force wins
      break;
   case 3:
      CHECK_VALUE(ub, "00100000");
      CHECK_VALUE(uz, "00100001");
      put(ub, "00000000", vhpiRelease);
      break;
   case 4:
      CHECK_VALUE(ub, "00000000");
      CHECK_VALUE(uz, "00000001");
      put(uz, "11110000", vhpiDepositPropagate);   // An output port
      break;
   case 5:
      CHECK_VALUE(uz, "11110000");
      CHECK_VALUE(top_z, "11110000");
      put(uy, "0", vhpiForcePropagate);
      break;
   case 6:
      CHECK_VALUE(uy, "0");
      CHECK_VALUE(top_y, "0");
      put(uy, "0", vhpiRelease);
      break;
   case 7:
      CHECK_VALUE(uy, "1");   // The value of the Verilog module again
      CHECK_VALUE(top_y, "1");
      return;
   }

   after_10ns();
}

static void start_of_sim(const vhpiCbDataT *cb_data)
{
   ua = VHPI_CHECK(vhpi_handle_by_name(":vhpi39:u:a", NULL));
   ub = VHPI_CHECK(vhpi_handle_by_name(":vhpi39:u:b", NULL));
   uy = VHPI_CHECK(vhpi_handle_by_name(":vhpi39:u:y", NULL));
   uz = VHPI_CHECK(vhpi_handle_by_name(":vhpi39:u:z", NULL));
   top_y = VHPI_CHECK(vhpi_handle_by_name(":vhpi39:y", NULL));
   top_z = VHPI_CHECK(vhpi_handle_by_name(":vhpi39:z", NULL));

   // The types of the component ports
   vhpiHandleT ta = VHPI_CHECK(vhpi_handle(vhpiType, ua));
   check_string(vhpi_get_str(vhpiNameP, ta), "STD_LOGIC");
   vhpi_release_handle(ta);

   vhpiHandleT tb = VHPI_CHECK(vhpi_handle(vhpiBaseType,
                                           vhpi_handle(vhpiType, ub)));
   check_string(vhpi_get_str(vhpiNameP, tb), "STD_ULOGIC_VECTOR");
   vhpi_release_handle(tb);

   fail_unless(vhpi_get(vhpiKindP, uz) == vhpiPortDeclK);
   fail_unless(vhpi_get(vhpiModeP, uz) == vhpiOutMode);

   vhpiHandleT u = VHPI_CHECK(vhpi_handle_by_name(":vhpi39:u", NULL));
   vhpiHandleT uz2 = VHPI_CHECK(vhpi_handle_by_name("z", u));
   fail_unless(vhpi_compare_handles(uz, uz2));
   vhpi_release_handle(uz2);
   vhpi_release_handle(u);

   CHECK_VALUE(ua, "0");
   CHECK_VALUE(uz, "00000001");

   vhpiCbDataT cb = {
      .reason = vhpiCbValueChange,
      .cb_rtn = value_change,
      .obj       = ub,
      .user_data = &b_changes,
   };
   VHPI_CHECK(vhpi_register_cb(&cb, 0));

   cb.obj = uz;
   cb.user_data = &z_changes;
   VHPI_CHECK(vhpi_register_cb(&cb, 0));

   after_10ns();
}

static void end_of_sim(const vhpiCbDataT *cb_data)
{
   vhpi_printf("b changed %d times, z changed %d times", b_changes,
               z_changes);
   // b: 10 (5), 20 (32), 40 (0) ns; z: 10, 20, 40, 50 ns
   fail_unless(b_changes == 3);
   fail_unless(z_changes == 4);
}

void vhpi39_startup(void)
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

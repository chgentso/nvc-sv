#include "vhpi_test.h"

#include <string.h>

static vhpiHandleT sig_s;
static vhpiHandleT sig_v;

static void check_value(const vhpiCbDataT *cb_data)
{
   vhpiCharT out[8];
   memset(out, 0, sizeof(out));
   vhpiValueT got = {
      .format    = vhpiStrVal,
      .bufSize   = sizeof(out),
      .value.str = out,
   };
   vhpi_get_value(sig_s, &got);
   check_error();
   fail_unless(strcmp((char *)out, "hi") == 0);

   vhpiCharT vout[16];
   memset(vout, 0, sizeof(vout));
   vhpiValueT vgot = {
      .format    = vhpiStrVal,
      .bufSize   = sizeof(vout),
      .value.str = vout,
   };
   vhpi_get_value(sig_v, &vgot);
   check_error();
   fail_unless(strcmp((char *)vout, "10100000") == 0);
   VHPI_CHECK(vhpi_control(vhpiFinish));
}

static void start_of_sim(const vhpiCbDataT *cb_data)
{
   vhpiHandleT root = vhpi_handle(vhpiRootInst, NULL);
   check_error();
   fail_if(root == NULL);

   sig_s = vhpi_handle_by_name("s", root);
   check_handle(sig_s);

   fail_unless(vhpi_put_value(sig_s, NULL, vhpiDeposit));
   vhpiErrorInfoT info;
   fail_unless(vhpi_check_error(&info) == vhpiError);
   vhpi_printf("expected null value error: %s", info.message);

   sig_v = vhpi_handle_by_name("v", root);
   check_handle(sig_v);
   vhpiCharT short_vec[9] = "1010";
   vhpiValueT vshort = {
      .format    = vhpiStrVal,
      .bufSize   = sizeof(short_vec),
      .value.str = short_vec,
   };
   VHPI_CHECK(vhpi_put_value(sig_v, &vshort, vhpiDepositPropagate));

   vhpiCharT badbuf[4] = "abc";
   vhpiValueT bad = {
      .format    = vhpiStrVal,
      .bufSize   = 0,
      .value.str = badbuf,
   };
   fail_unless(vhpi_put_value(sig_s, &bad, vhpiDepositPropagate));
   fail_unless(vhpi_check_error(&info) == vhpiError);
   vhpi_printf("expected invalid string error: %s", info.message);

   vhpiCharT shortbuf[16];
   memset(shortbuf, 'Z', sizeof(shortbuf));
   strcpy((char *)shortbuf, "hi");
   vhpiValueT val = {
      .format    = vhpiStrVal,
      .bufSize   = sizeof(shortbuf),
      .value.str = shortbuf,
   };
   VHPI_CHECK(vhpi_put_value(sig_s, &val, vhpiDepositPropagate));

   static vhpiTimeT delay = { .low = 1000000 };
   vhpiCbDataT cb = {
      .reason = vhpiCbAfterDelay,
      .cb_rtn = check_value,
      .time   = &delay,
   };
   VHPI_CHECK(vhpi_register_cb(&cb, 0));
}

void compat0321_vhpi_startup(void)
{
   vhpiCbDataT cb_data = {
      .reason = vhpiCbStartOfSimulation,
      .cb_rtn = start_of_sim,
   };
   vhpi_register_cb(&cb_data, 0);
   check_error();
}

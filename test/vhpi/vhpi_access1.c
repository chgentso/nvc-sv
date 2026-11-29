// A Verilog signal the access plan hides gives a "not visible" error when
// a VHPI tool looks it up by name (vhpi_access1.vhd, vhpi_access1.sv)

#include "vhpi_test.h"

#include <stdio.h>

static void lookup(const char *name)
{
   vhpiHandleT h = vhpi_handle_by_name(name, NULL);
   vhpiErrorInfoT info;
   if (vhpi_check_error(&info))
      vhpi_printf("%s: %s", name, info.message);
   else if (h != NULL) {
      vhpi_printf("%s: found", name);
      vhpi_release_handle(h);
   }
}

static void start_of_sim(const vhpiCbDataT *cb_data)
{
   lookup(":vhpi_access1:y");             // VHDL signal
   lookup(":vhpi_access1:dut:w");         // Hidden Verilog net
   lookup(":vhpi_access1:dut:u0:t1");     // Hidden, below an instance
   lookup(":vhpi_access1:dut:cnt");       // Visible: read by an initial block
   lookup(":vhpi_access1:dut:nothere");   // No such name
}

void vhpi_access1_startup(void)
{
   vhpiCbDataT cb_data = {
      .reason = vhpiCbStartOfSimulation,
      .cb_rtn = start_of_sim,
   };
   VHPI_CHECK(vhpi_register_cb(&cb_data, 0));
}

#include "vpi_test.h"

#include <string.h>

// Nets which only the waveform dump reads are fed to it by the core engine
// without a current value in their kernel signals.  A VPI client reads
// them, watches them and reads them again: each use takes the net off that
// path and must see the value the engine holds

static int comb_xor_changes = 0;
static int ff_q_changes = 0;
static int last_comb_xor = -1;
static int last_ff_q = -1;

static int get_int(vpiHandle h)
{
   s_vpi_value val = { .format = vpiIntVal };
   vpi_get_value(h, &val);
   check_error();
   return val.value.integer;
}

static const char *get_str(vpiHandle h, PLI_INT32 fmt)
{
   s_vpi_value val = { .format = fmt };
   vpi_get_value(h, &val);
   check_error();
   return val.value.str;
}

static PLI_INT32 on_comb_xor_change(p_cb_data cb)
{
   comb_xor_changes++;
   last_comb_xor = cb->value->value.integer;
   return 0;
}

static PLI_INT32 on_ff_q_change(p_cb_data cb)
{
   ff_q_changes++;
   last_ff_q = cb->value->value.integer;
   return 0;
}

// Read nets before anything has watched them
static PLI_INT32 at_10ns(p_cb_data cb)
{
   vpiHandle comb_sum = vpi_test_lookup("vpi_wdirect1.u_dut.comb_sum");
   vpiHandle comb_xor = vpi_test_lookup("vpi_wdirect1.u_dut.comb_xor");
   vpiHandle ff_q     = vpi_test_lookup("vpi_wdirect1.u_dut.ff_q");
   vpiHandle ff_2s    = vpi_test_lookup("vpi_wdirect1.u_dut.ff_2s");
   vpiHandle wide_q   = vpi_test_lookup("vpi_wdirect1.u_dut.wide_q");

   check_int(get_int(comb_sum), 0x11);
   check_int(get_int(ff_q), 0x05);
   check_int(get_int(comb_xor), 0x14);
   check_int(get_int(ff_2s), 0x1234);
   check_string(get_str(wide_q, vpiHexStrVal), "0123456789abcdeffedcba98");
   check_string(get_str(comb_xor, vpiBinStrVal), "00010100");
   return 0;
}

// Attach value change callbacks in the middle of the simulation
static PLI_INT32 at_14ns(p_cb_data cb)
{
   vpiHandle comb_xor = vpi_test_lookup("vpi_wdirect1.u_dut.comb_xor");
   vpiHandle ff_q     = vpi_test_lookup("vpi_wdirect1.u_dut.ff_q");

   // din changed to 0x20 at 12ns
   check_int(get_int(comb_xor), 0x05 ^ 0x30);

   static s_vpi_value v1 = { .format = vpiIntVal };
   s_cb_data cb1 = {
      .reason = cbValueChange,
      .cb_rtn = on_comb_xor_change,
      .obj    = comb_xor,
      .value  = &v1,
   };
   check_handle(vpi_register_cb(&cb1));

   static s_vpi_value v2 = { .format = vpiIntVal };
   s_cb_data cb2 = {
      .reason = cbValueChange,
      .cb_rtn = on_ff_q_change,
      .obj    = ff_q,
      .value  = &v2,
   };
   check_handle(vpi_register_cb(&cb2));
   return 0;
}

static PLI_INT32 at_18ns(p_cb_data cb)
{
   vpiHandle ff_q = vpi_test_lookup("vpi_wdirect1.u_dut.ff_q");
   vpiHandle comb_xor = vpi_test_lookup("vpi_wdirect1.u_dut.comb_xor");

   check_int(get_int(ff_q), 0x30);
   check_int(get_int(comb_xor), 0x00);
   check_int(ff_q_changes, 1);
   check_int(comb_xor_changes, 1);
   return 0;
}

// Nets which were never read before are read late, after many changes
static PLI_INT32 at_48ns(p_cb_data cb)
{
   vpiHandle comb_sum = vpi_test_lookup("vpi_wdirect1.u_dut.comb_sum");
   vpiHandle ff_2s    = vpi_test_lookup("vpi_wdirect1.u_dut.ff_2s");
   vpiHandle wide_q   = vpi_test_lookup("vpi_wdirect1.u_dut.wide_q");
   vpiHandle dout     = vpi_test_lookup("vpi_wdirect1.dout");

   check_int(get_int(comb_sum), 0x15);
   check_int(get_int(dout), 0x00);
   check_int(get_int(ff_2s), 0x1234 + 0x20 + 0x03 + 0x04 + 0x05);
   check_string(get_str(wide_q, vpiHexStrVal), "89abcdeffedcba9820030405");
   return 0;
}

static PLI_INT32 at_58ns(p_cb_data cb)
{
   vpiHandle wide_q = vpi_test_lookup("vpi_wdirect1.u_dut.wide_q");
   check_string(get_str(wide_q, vpiHexStrVal), "abcdeffedcba982003040506");
   return 0;
}

static PLI_INT32 start_of_sim(p_cb_data cb)
{
   vpi_test_cb(cbAfterDelay, at_10ns, 10, NULL);
   vpi_test_cb(cbAfterDelay, at_14ns, 14, NULL);
   vpi_test_cb(cbAfterDelay, at_18ns, 18, NULL);
   vpi_test_cb(cbAfterDelay, at_48ns, 48, NULL);
   vpi_test_cb(cbAfterDelay, at_58ns, 58, NULL);
   return 0;
}

static PLI_INT32 end_of_sim(p_cb_data cb)
{
   // The changes at 15, 22, 25, 32, 35, 42, 45, 52 and 55ns
   check_int(comb_xor_changes, 9);
   check_int(last_comb_xor, 0x00);
   check_int(ff_q_changes, 5);
   check_int(last_ff_q, 0x16);
   vpi_test_pass();
   return 0;
}

void vpi_wdirect1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, start_of_sim, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, end_of_sim, 0, NULL);
}
